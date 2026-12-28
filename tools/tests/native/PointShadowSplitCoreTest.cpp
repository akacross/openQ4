// Copyright (C) 2026 DarkMatter Productions
//

#include "src/renderer/PointShadowSplitCore.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>

static int g_failures = 0;

static void Expect( bool condition, const char *message ) {
	if ( !condition ) {
		std::fprintf( stderr, "FAIL: %s\n", message );
		++g_failures;
	}
}

static bool Near( float a, float b, float tolerance ) {
	return std::fabs( a - b ) <= tolerance;
}

static void TestMoversSize( void ) {
	Expect( PointShadowSplit_MoversSize( 512, 0 ) == 512, "step 0 keeps the static size" );
	Expect( PointShadowSplit_MoversSize( 512, 1 ) == 256, "step 1 halves the size" );
	Expect( PointShadowSplit_MoversSize( 512, 2 ) == 128, "step 2 quarters the size" );
	Expect( PointShadowSplit_MoversSize( 512, 9 ) == 128, "steps past two are clamped" );
	Expect( PointShadowSplit_MoversSize( 512, -3 ) == 512, "negative steps are clamped" );
	Expect( PointShadowSplit_MoversSize( 256, 2 ) == 128, "the smallest tier is the floor" );
	Expect( PointShadowSplit_MoversSize( 128, 2 ) == 128, "the smallest static cube has no lower tier" );
	Expect( PointShadowSplit_MoversSize( 2048, 2 ) == 512, "large cubes step down too" );
	Expect( PointShadowSplit_MoversSize( 0, 1 ) == 0, "no cube has no movers cube" );
}

static void TestReceiverScaling( void ) {
	const float scale = 0.75f;
	const pointShadowSplitReceiver_t same = PointShadowSplit_Receiver( scale, 512, 512 );
	Expect( !same.ownKernel, "equal cubes are combined lookup by lookup" );
	Expect( same.texelScale == 2.0f / 512.0f && same.texelBias == scale / 512.0f, "equal cubes use one texel and one bias" );
	const pointShadowSplitReceiver_t half = PointShadowSplit_Receiver( scale, 512, 256 );
	Expect( half.ownKernel, "a smaller movers cube is filtered by itself" );
	Expect( half.texelScale == same.texelScale * 2.0f, "the filter steps by the movers texel" );
	Expect( Near( half.texelBias, same.texelBias * 2.0f, 1.0e-9f ), "the bias grows with the movers texel" );
	const pointShadowSplitReceiver_t quarter = PointShadowSplit_Receiver( scale, 512, 128 );
	Expect( Near( quarter.texelBias, same.texelBias * 4.0f, 1.0e-9f ), "two tiers take four times the bias" );
	Expect( PointShadowSplit_FilterReach( 1.0f, 2.0f / 256.0f ) == 2.0f * PointShadowSplit_FilterReach( 1.0f, 2.0f / 512.0f ),
		"the filter's reach scales with the texel" );
	Expect( PointShadowSplit_FilterReach( std::numeric_limits<float>::quiet_NaN(), 0.01f ) == PointShadowSplit_FilterReach( 0.0f, 0.01f ),
		"an invalid radius counts as none" );
}

static bool Inside( const float packed[4], float x, float y, float z ) {
	return x * packed[0] + y * packed[1] + z * packed[2] >= packed[3] * std::sqrt( x * x + y * y + z * z );
}

// Every point of every sphere must stay inside the merged cone.
static bool CoversSphere( const float packed[4], const float center[3], float radius ) {
	for ( int i = 0; i < 64; ++i ) {
		const float z = 1.0f - 2.0f * ( static_cast<float>( i ) + 0.5f ) / 64.0f;
		const float ring = std::sqrt( 1.0f - z * z );
		for ( int j = 0; j < 64; ++j ) {
			const float phi = 6.2831853f * static_cast<float>( j ) / 64.0f;
			if ( !Inside( packed, center[0] + radius * ring * std::cos( phi ),
					center[1] + radius * ring * std::sin( phi ), center[2] + radius * z ) ) {
				return false;
			}
		}
	}
	return true;
}

static void TestCone( void ) {
	pointShadowCone_t cone;
	float packed[4];
	PointShadowCone_Clear( cone );
	PointShadowCone_Pack( cone, 0.1f, packed );
	Expect( !Inside( packed, 1.0f, 0.0f, 0.0f ) && !Inside( packed, 0.0f, -1.0f, 0.0f ), "an empty cone passes nothing" );

	const float first[3] = { 100.0f, 0.0f, 0.0f };
	PointShadowCone_AddSphere( cone, first, 20.0f );
	PointShadowCone_Pack( cone, 0.0f, packed );
	Expect( CoversSphere( packed, first, 20.0f ), "one caster is covered" );
	Expect( !Inside( packed, 0.0f, 1.0f, 0.0f ) && !Inside( packed, -1.0f, 0.0f, 0.0f ), "one small caster leaves most directions out" );

	const float reachOnly[3] = { 100.0f, 24.0f, 0.0f };
	Expect( !Inside( packed, reachOnly[0], reachOnly[1], reachOnly[2] ), "a direction just past the caster is out" );
	PointShadowCone_Pack( cone, 0.1f, packed );
	Expect( Inside( packed, reachOnly[0], reachOnly[1], reachOnly[2] ), "the filter's reach brings it in" );

	// a set of casters in every arrangement the merge distinguishes
	const float centers[7][3] = {
		{ 100.0f, 0.0f, 0.0f }, { 90.0f, 60.0f, 10.0f }, { 50.0f, -80.0f, 30.0f }, { 100.0f, 0.001f, 0.0f },
		{ 200.0f, 2.0f, 1.0f }, { 20.0f, 90.0f, -70.0f }, { -10.0f, 100.0f, 40.0f }
	};
	const float radii[7] = { 5.0f, 12.0f, 30.0f, 40.0f, 1.0f, 8.0f, 3.0f };
	bool covered = true;
	for ( int start = 0; start < 7; ++start ) {
		PointShadowCone_Clear( cone );
		for ( int i = 0; i < 7; ++i ) {
			PointShadowCone_AddSphere( cone, centers[( start + i ) % 7], radii[( start + i ) % 7] );
			PointShadowCone_Pack( cone, 0.0f, packed );
			for ( int j = 0; j <= i; ++j ) {
				covered &= CoversSphere( packed, centers[( start + j ) % 7], radii[( start + j ) % 7] );
			}
		}
		Expect( !cone.full, "casters on one side of the light do not make the cone full" );
	}
	Expect( covered, "every caster stays covered in any order" );

	const float behind[3] = { -100.0f, 0.0f, 0.0f };
	PointShadowCone_Clear( cone );
	PointShadowCone_AddSphere( cone, first, 20.0f );
	PointShadowCone_AddSphere( cone, behind, 20.0f );
	PointShadowCone_Pack( cone, 0.0f, packed );
	Expect( CoversSphere( packed, first, 20.0f ) && CoversSphere( packed, behind, 20.0f ), "opposite casters are both covered" );

	PointShadowCone_Clear( cone );
	PointShadowCone_AddSphere( cone, first, 100.0f );
	PointShadowCone_Pack( cone, 0.0f, packed );
	Expect( cone.full && Inside( packed, -1.0f, 0.0f, 0.0f ) && Inside( packed, 0.0f, 0.0f, 1.0f ), "a caster around the light covers every direction" );

	const float invalid[3] = { std::numeric_limits<float>::quiet_NaN(), 0.0f, 0.0f };
	PointShadowCone_Clear( cone );
	PointShadowCone_AddSphere( cone, invalid, 1.0f );
	Expect( cone.full, "an invalid caster covers every direction" );
}

static void TestFaceKeys( void ) {
	pointShadowFaceKeys_t resident;
	pointShadowFaceKeys_t wanted;
	std::memset( &resident, 0, sizeof( resident ) );

	// a wall on +X, a beam across +X and +Y, a crate on -Z
	PointShadowFaceKeys_Add( resident, 0, 0x1234u );
	PointShadowFaceKeys_Add( resident, 0, 0x9999u );
	PointShadowFaceKeys_Add( resident, 2, 0x9999u );
	PointShadowFaceKeys_Add( resident, 5, 0x77u );

	std::memset( &wanted, 0, sizeof( wanted ) );
	PointShadowFaceKeys_Add( wanted, 5, 0x77u );
	PointShadowFaceKeys_Add( wanted, 2, 0x9999u );
	PointShadowFaceKeys_Add( wanted, 0, 0x9999u );
	PointShadowFaceKeys_Add( wanted, 0, 0x1234u );
	Expect( PointShadowFaceKeys_DirtyMask( true, resident, wanted ) == 0, "the order casters arrive in is not part of a face" );
	Expect( PointShadowFaceKeys_DirtyMask( false, resident, wanted ) == POINT_SHADOW_ALL_FACES, "an unusable cube keeps no face" );

	// the spanning beam changes: both faces it reaches, no other
	std::memset( &wanted, 0, sizeof( wanted ) );
	PointShadowFaceKeys_Add( wanted, 0, 0x1234u );
	PointShadowFaceKeys_Add( wanted, 0, 0x9998u );
	PointShadowFaceKeys_Add( wanted, 2, 0x9998u );
	PointShadowFaceKeys_Add( wanted, 5, 0x77u );
	Expect( PointShadowFaceKeys_DirtyMask( true, resident, wanted ) == ( ( 1 << 0 ) | ( 1 << 2 ) ), "a caster over two faces dirties both" );

	// the crate crosses from -Z to -Y: the face it left and the one it entered
	wanted = resident;
	wanted.sum[5] = 0;
	wanted.count[5] = 0;
	PointShadowFaceKeys_Add( wanted, 3, 0x78u );
	Expect( PointShadowFaceKeys_DirtyMask( true, resident, wanted ) == ( ( 1 << 5 ) | ( 1 << 3 ) ), "a caster that crosses dirties the face it left" );

	// the crate is removed
	wanted = resident;
	wanted.sum[5] = 0;
	wanted.count[5] = 0;
	Expect( PointShadowFaceKeys_DirtyMask( true, resident, wanted ) == ( 1 << 5 ), "a removed caster dirties the face it was on" );

	// a caster whose hash happens to be zero is still counted
	wanted = resident;
	PointShadowFaceKeys_Add( wanted, 4, 0u );
	Expect( PointShadowFaceKeys_DirtyMask( true, resident, wanted ) == ( 1 << 4 ), "the caster count is part of a face" );

	pointShadowFaceKeys_t local;
	pointShadowFaceKeys_t global;
	pointShadowFaceKeys_t both;
	std::memset( &local, 0, sizeof( local ) );
	std::memset( &global, 0, sizeof( global ) );
	PointShadowFaceKeys_Add( global, 1, 5u );
	PointShadowFaceKeys_Add( local, 1, 7u );
	PointShadowFaceKeys_Combine( global, local, both );
	Expect( both.sum[1] == 12u && both.count[1] == 2, "the GLOBAL map holds both ownerships" );
	PointShadowFaceKeys_Combine( both, local, both );
	Expect( both.count[1] == 3, "a set can be combined in place" );
	Expect( PointShadowFaceMask_Count( POINT_SHADOW_ALL_FACES ) == 6 && PointShadowFaceMask_Count( 0x21 ) == 2 && PointShadowFaceMask_Count( 0 ) == 0,
		"faces are counted from the mask" );
}

static void TestReasonNames( void ) {
	for ( int i = 0; i < POINT_SHADOW_SPLIT_REASON_COUNT; ++i ) {
		Expect( std::strcmp( PointShadowSplit_ReasonName( i ), "unknown" ) != 0, "every reason has a name" );
		for ( int j = 0; j < i; ++j ) {
			Expect( std::strcmp( PointShadowSplit_ReasonName( i ), PointShadowSplit_ReasonName( j ) ) != 0, "reason names differ" );
		}
	}
	Expect( std::strcmp( PointShadowSplit_ReasonName( POINT_SHADOW_SPLIT_REASON_COUNT ), "unknown" ) == 0, "a value past the end has no name" );
}

int main( void ) {
	TestMoversSize();
	TestReceiverScaling();
	TestCone();
	TestFaceKeys();
	TestReasonNames();
	if ( g_failures != 0 ) {
		std::fprintf( stderr, "%d point shadow split check(s) failed\n", g_failures );
		return 1;
	}
	std::printf( "Point shadow split core: ok\n" );
	return 0;
}
