// Copyright (C) 2026 DarkMatter Productions
//

#ifndef __POINT_SHADOW_SPLIT_CORE_H__
#define __POINT_SHADOW_SPLIT_CORE_H__

/*
===============================================================================

	Point-shadow cube split and per-face cache invalidation.

	Backend-neutral, header-only policy shared by OpenGL and Vulkan:
	- A light whose static casters are resident can leave that cube where it is
	  and draw only its live casters into a second, movers-only cube. Receivers
	  then keep the nearer of the two depths. The movers cube may be one or two
	  power-of-two tiers smaller; its filter radius stays the same number of its
	  own texels and its texel depth bias grows with the texel.
	- The directions the live casters can shadow are bounded by one cone around
	  the light, so a receiver outside it never reads the movers cube.
	- A resident cube remembers which static casters reach each face. When the
	  set changes, only the faces whose set changed are rendered again.

===============================================================================
*/

#include <cmath>

static const int POINT_SHADOW_CUBE_FACES = 6;
static const int POINT_SHADOW_ALL_FACES = ( 1 << POINT_SHADOW_CUBE_FACES ) - 1;
static const int POINT_SHADOW_SPLIT_MAX_TIER_STEP = 2;
static const int POINT_SHADOW_SPLIT_MIN_FACE_SIZE = 128;

// Why a light with live casters over a resident cube was composed into a copy
// instead of split. Reported by name; the light is shadowed the same way.
typedef enum {
	POINT_SHADOW_SPLIT_OK = 0,
	POINT_SHADOW_SPLIT_DISABLED,		// r_shadowMapPointSplit 0
	POINT_SHADOW_SPLIT_DEBUG_VIEW,		// a debug mode or the overlay shows one cube
	POINT_SHADOW_SPLIT_COMPARE,			// the receivers decode packed colour depth
	POINT_SHADOW_SPLIT_VOLUMETRIC,		// the volumetric march reads the light's one cube
	POINT_SHADOW_SPLIT_CLUSTERED,		// clustered records name one cube per pass
	POINT_SHADOW_SPLIT_SHARED_DOMAIN,	// the sealed shared stream describes one cube per pass
	POINT_SHADOW_SPLIT_TRANSLUCENT,		// translucent moments need the ordinary receiver
	POINT_SHADOW_SPLIT_PROGRAM,			// a split receiver program or pipeline is missing
	POINT_SHADOW_SPLIT_RESOURCES,		// no movers cube, descriptor or render
	POINT_SHADOW_SPLIT_REASON_COUNT
} pointShadowSplitReason_t;

static inline const char *PointShadowSplit_ReasonName( int reason ) {
	switch ( reason ) {
	case POINT_SHADOW_SPLIT_OK:
		return "split";
	case POINT_SHADOW_SPLIT_DISABLED:
		return "disabled";
	case POINT_SHADOW_SPLIT_DEBUG_VIEW:
		return "debugView";
	case POINT_SHADOW_SPLIT_COMPARE:
		return "noDepthCompare";
	case POINT_SHADOW_SPLIT_VOLUMETRIC:
		return "volumetric";
	case POINT_SHADOW_SPLIT_CLUSTERED:
		return "clustered";
	case POINT_SHADOW_SPLIT_SHARED_DOMAIN:
		return "sharedDomain";
	case POINT_SHADOW_SPLIT_TRANSLUCENT:
		return "translucent";
	case POINT_SHADOW_SPLIT_PROGRAM:
		return "program";
	case POINT_SHADOW_SPLIT_RESOURCES:
		return "resources";
	default:
		return "unknown";
	}
}

// The movers cube's face size: the static size, or one or two tiers below it.
// Never larger than the static cube and never below the smallest tier.
static inline int PointShadowSplit_MoversSize( int staticSize, int tierStep ) {
	int size = staticSize > 0 ? staticSize : 0;
	int step = tierStep < 0 ? 0
		: ( tierStep > POINT_SHADOW_SPLIT_MAX_TIER_STEP ? POINT_SHADOW_SPLIT_MAX_TIER_STEP : tierStep );
	while ( step > 0 && size / 2 >= POINT_SHADOW_SPLIT_MIN_FACE_SIZE ) {
		size /= 2;
		--step;
	}
	return size;
}

typedef struct pointShadowSplitReceiver_s {
	float	texelScale;		// edge of one movers texel on a face spanning [-1, 1]
	float	texelBias;		// receiver depth bias of one movers texel
	bool	ownKernel;		// the movers cube is filtered by itself, on its own texels
} pointShadowSplitReceiver_t;

// What the receiver filters the movers cube with. texelBiasScale is the depth
// bias in texels, as the light's receiver settings give it for a cube of
// moversSize, so a wider texel takes a wider bias within the same world cap.
static inline pointShadowSplitReceiver_t PointShadowSplit_Receiver(
		float texelBiasScale, int staticSize, int moversSize ) {
	pointShadowSplitReceiver_t receiver;
	const int safeMovers = moversSize > 0 ? moversSize : ( staticSize > 0 ? staticSize : 1 );
	receiver.texelScale = 2.0f / static_cast<float>( safeMovers );
	receiver.texelBias = texelBiasScale / static_cast<float>( safeMovers );
	receiver.ownKernel = safeMovers != staticSize;
	return receiver;
}

// Radians a receiver's filter can reach from its own direction: the radius,
// two texels of the grid kernel past it and the bilinear footprint. One texel
// spans at most texelScale radians, at the centre of a face.
static inline float PointShadowSplit_FilterReach( float filterRadius, float texelScale ) {
	const float radius = std::isfinite( static_cast<double>( filterRadius ) ) && filterRadius > 0.0f
		? filterRadius : 0.0f;
	const float texel = std::isfinite( static_cast<double>( texelScale ) ) && texelScale > 0.0f
		? texelScale : 0.0f;
	return texel * ( radius + 4.0f );
}

// A cone from the light around every direction a live caster can cover.
typedef struct pointShadowCone_s {
	float	axis[3];
	float	halfAngle;		// radians, < 0 while empty
	bool	full;			// every direction
} pointShadowCone_t;

static const float POINT_SHADOW_CONE_PI = 3.14159265358979f;

static inline void PointShadowCone_Clear( pointShadowCone_t &cone ) {
	cone.axis[0] = 1.0f;
	cone.axis[1] = 0.0f;
	cone.axis[2] = 0.0f;
	cone.halfAngle = -1.0f;
	cone.full = false;
}

// Adds a sphere given by its centre relative to the light. A sphere that
// holds the light, or a value that is not a number, makes the cone full.
static inline void PointShadowCone_AddSphere( pointShadowCone_t &cone, const float center[3], float radius ) {
	if ( cone.full ) {
		return;
	}
	const double x = center[0];
	const double y = center[1];
	const double z = center[2];
	const double distance = std::sqrt( x * x + y * y + z * z );
	if ( !std::isfinite( distance ) || !std::isfinite( static_cast<double>( radius ) )
			|| radius < 0.0f || distance <= static_cast<double>( radius ) * 1.0001 ) {
		cone.full = true;
		return;
	}
	const double direction[3] = { x / distance, y / distance, z / distance };
	const double angle = std::asin( static_cast<double>( radius ) / distance );
	if ( cone.halfAngle < 0.0f ) {
		for ( int i = 0; i < 3; ++i ) {
			cone.axis[i] = static_cast<float>( direction[i] );
		}
		cone.halfAngle = static_cast<float>( angle );
		return;
	}
	double cosine = cone.axis[0] * direction[0] + cone.axis[1] * direction[1] + cone.axis[2] * direction[2];
	cosine = cosine < -1.0 ? -1.0 : ( cosine > 1.0 ? 1.0 : cosine );
	const double between = std::acos( cosine );
	const double current = cone.halfAngle;
	if ( between + angle <= current ) {
		return;
	}
	if ( between + current <= angle ) {
		for ( int i = 0; i < 3; ++i ) {
			cone.axis[i] = static_cast<float>( direction[i] );
		}
		cone.halfAngle = static_cast<float>( angle );
		return;
	}
	const double merged = ( between + angle + current ) * 0.5;
	const double sine = std::sin( between );
	if ( merged >= POINT_SHADOW_CONE_PI || sine < 1.0e-4 ) {
		// opposite directions leave the axis between them undefined
		if ( merged >= POINT_SHADOW_CONE_PI || between > 1.0 ) {
			cone.full = true;
		} else if ( between + angle > current ) {
			cone.halfAngle = static_cast<float>( between + angle );
		}
		return;
	}
	// turn the axis toward the new sphere until both edges are covered
	const double turn = merged - current;
	const double keep = std::sin( between - turn ) / sine;
	const double take = std::sin( turn ) / sine;
	double length = 0.0;
	double axis[3];
	for ( int i = 0; i < 3; ++i ) {
		axis[i] = cone.axis[i] * keep + direction[i] * take;
		length += axis[i] * axis[i];
	}
	length = std::sqrt( length );
	if ( !( length > 1.0e-6 ) ) {
		cone.full = true;
		return;
	}
	for ( int i = 0; i < 3; ++i ) {
		cone.axis[i] = static_cast<float>( axis[i] / length );
	}
	cone.halfAngle = static_cast<float>( merged );
}

// The receiver's test, dot( v, xyz ) >= w * length( v ), with the filter's
// reach and a little rounding room added. An empty cone passes no direction.
static inline void PointShadowCone_Pack( const pointShadowCone_t &cone, float reach, float packed[4] ) {
	packed[0] = cone.axis[0];
	packed[1] = cone.axis[1];
	packed[2] = cone.axis[2];
	if ( cone.full ) {
		packed[3] = -2.0f;
		return;
	}
	if ( cone.halfAngle < 0.0f ) {
		packed[3] = 2.0f;
		return;
	}
	const float angle = cone.halfAngle + ( reach > 0.0f ? reach : 0.0f ) + 0.002f;
	packed[3] = angle >= POINT_SHADOW_CONE_PI ? -2.0f : std::cos( angle );
}

// The static casters that reach each face of a point light's cube. Hashes are
// added, so the order casters arrive in does not matter, and a caster that
// moves, leaves or is removed changes exactly the faces it reached before and
// reaches now. A face is an exact 90 degree view with no border of its own (a
// filter that crosses a seam reads the neighbouring face), so a caster outside
// a face's pyramid cannot change it.
typedef struct pointShadowFaceKeys_s {
	unsigned int	sum[POINT_SHADOW_CUBE_FACES];
	int				count[POINT_SHADOW_CUBE_FACES];
} pointShadowFaceKeys_t;

static inline void PointShadowFaceKeys_Add( pointShadowFaceKeys_t &keys, int face, unsigned int casterHash ) {
	if ( face >= 0 && face < POINT_SHADOW_CUBE_FACES ) {
		keys.sum[face] += casterHash;
		keys.count[face]++;
	}
}

static inline void PointShadowFaceKeys_Combine( const pointShadowFaceKeys_t &a,
		const pointShadowFaceKeys_t &b, pointShadowFaceKeys_t &out ) {
	for ( int face = 0; face < POINT_SHADOW_CUBE_FACES; ++face ) {
		const unsigned int sum = a.sum[face] + b.sum[face];
		const int count = a.count[face] + b.count[face];
		out.sum[face] = sum;
		out.count[face] = count;
	}
}

// The faces to render again. Anything but a changed caster set (the light, the
// size, the formats, a cube that was never keyed) leaves no face usable.
static inline int PointShadowFaceKeys_DirtyMask( bool usable,
		const pointShadowFaceKeys_t &resident, const pointShadowFaceKeys_t &wanted ) {
	if ( !usable ) {
		return POINT_SHADOW_ALL_FACES;
	}
	int mask = 0;
	for ( int face = 0; face < POINT_SHADOW_CUBE_FACES; ++face ) {
		if ( resident.sum[face] != wanted.sum[face] || resident.count[face] != wanted.count[face] ) {
			mask |= 1 << face;
		}
	}
	return mask;
}

static inline int PointShadowFaceMask_Count( int mask ) {
	int count = 0;
	for ( int face = 0; face < POINT_SHADOW_CUBE_FACES; ++face ) {
		count += ( mask >> face ) & 1;
	}
	return count;
}

#endif /* !__POINT_SHADOW_SPLIT_CORE_H__ */
