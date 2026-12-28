#version 130

// GTAO and bent normals over the surface buffer (REN-23). The marked lines are
// Vulkan/shaders/surface_ao.glsl; draw_surfacebuffer.cpp compiles one program
// per pass by defining SURFACE_AO_MODE after the version line.

#define SURFACE_AO_LINEAR 0
#define SURFACE_AO_MIP 1
#define SURFACE_AO_OCCLUSION 2
#define SURFACE_AO_TEMPORAL 3
#define SURFACE_AO_FILTER 4
#define SURFACE_AO_FIELD 5
#define SURFACE_AO_DEBUG 6
#ifndef SURFACE_AO_MODE
#define SURFACE_AO_MODE SURFACE_AO_DEBUG
#endif

uniform sampler2D LinearDepth;
uniform sampler2D SurfaceMap;
uniform sampler2D WorldDepth;
uniform sampler2D FinalDepth;
uniform sampler2D ClassicDepth;
uniform sampler2D Occlusion;
uniform sampler2D History;
uniform sampler2D HistoryInfo;

uniform vec4 projection;
uniform vec4 depthInfo;
uniform vec4 params;
uniform vec4 viewInfo;
uniform vec4 sourceInfo;
uniform vec4 bentInfo;
uniform vec4 frameInfo;
uniform vec4 filterInfo;
uniform vec4 viewToWorld0, viewToWorld1, viewToWorld2;
uniform vec4 reproject0, reproject1, reproject2;
uniform vec4 previousProjection;

#if SURFACE_AO_MODE == SURFACE_AO_TEMPORAL
#define SURFACE_AO_OUT gl_FragData[0]
#define SURFACE_AO_OUT_INFO gl_FragData[1]
#else
#define SURFACE_AO_OUT gl_FragColor
#endif

// [surface-ao-body]
const float kPi = 3.14159265;
const float kHalfPi = 1.57079633;
const float kMaxDepth = 60000.0;
const float kOpenBentLength = 2.0 / 3.0;

vec2 EncodeOctahedral( vec3 n ) {
	vec3 a = abs( n );
	vec2 e = n.xy / max( a.x + a.y + a.z, 1.0e-12 );
	if ( n.z < 0.0 ) {
		e = ( vec2( 1.0 ) - abs( e.yx ) ) * vec2( e.x >= 0.0 ? 1.0 : -1.0, e.y >= 0.0 ? 1.0 : -1.0 );
	}
	return e;
}

vec3 DecodeOctahedral( vec2 e ) {
	vec3 v = vec3( e, 1.0 - abs( e.x ) - abs( e.y ) );
	float fold = max( -v.z, 0.0 );
	v.x += v.x >= 0.0 ? -fold : fold;
	v.y += v.y >= 0.0 ? -fold : fold;
	return normalize( v );
}

vec3 SafeNormal( vec3 v, vec3 fallback ) {
	float lengthSq = dot( v, v );
	return lengthSq > 1.0e-12 ? v * inversesqrt( lengthSq ) : fallback;
}

// View depth of a hardware depth; -1 where nothing was drawn.
float LinearizeDepth( float depth ) {
	if ( depth >= 0.99999 ) {
		return -1.0;
	}
	float denom = depth + depthInfo.x;
	if ( abs( denom ) < 0.000005 ) {
		denom = denom < 0.0 ? -0.000005 : 0.000005;
	}
	float viewDepth = -depthInfo.y / denom;
	return viewDepth > 0.0 ? min( viewDepth, kMaxDepth ) : -1.0;
}

// One coarser texel from four view depths: the reciprocal mean of the texels
// that belong to the nearest surface.
float FilterDepthBlock( vec4 depths, float radius ) {
	vec4 present = step( vec4( 0.0 ), depths );
	vec4 candidates = mix( vec4( 1.0e30 ), depths, present );
	float nearest = min( min( candidates.x, candidates.y ), min( candidates.z, candidates.w ) );
	if ( nearest > 1.0e29 ) {
		return -1.0;
	}
	vec4 weights = present * clamp( vec4( 1.0 ) - ( depths - nearest ) / max( radius, 1.0e-3 ), 0.0, 1.0 );
	return dot( weights, vec4( 1.0 ) ) / dot( weights, vec4( 1.0 ) / max( depths, vec4( 1.0e-6 ) ) );
}

#if SURFACE_AO_MODE == SURFACE_AO_LINEAR

void main() {
	ivec2 pixel = min( ivec2( gl_FragCoord.xy ), ivec2( viewInfo.xy ) - 1 );
	SURFACE_AO_OUT = vec4( LinearizeDepth( texelFetch( WorldDepth, pixel, 0 ).x ), 0.0, 0.0, 1.0 );
}

#elif SURFACE_AO_MODE == SURFACE_AO_MIP

// filterInfo.xy is the size of the finer level, whose texels are LinearDepth's
// level 0 while this pass draws.
void main() {
	ivec2 base = ivec2( gl_FragCoord.xy ) * 2;
	ivec2 last = ivec2( filterInfo.xy ) - 1;
	vec4 depths = vec4(
		texelFetch( LinearDepth, min( base, last ), 0 ).x,
		texelFetch( LinearDepth, min( base + ivec2( 1, 0 ), last ), 0 ).x,
		texelFetch( LinearDepth, min( base + ivec2( 0, 1 ), last ), 0 ).x,
		texelFetch( LinearDepth, min( base + ivec2( 1, 1 ), last ), 0 ).x );
	SURFACE_AO_OUT = vec4( FilterDepthBlock( depths, params.x ), 0.0, 0.0, 1.0 );
}

#else

// ---- shared by every pass that reads the pyramid

float ViewDepthAt( ivec2 pixel ) {
	return texelFetch( LinearDepth, pixel, 0 ).x;
}

// Eye-space position of a point given in view pixels.
vec3 ViewPosition( vec2 position, float viewDepth ) {
	vec2 ndc = position / viewInfo.xy * 2.0 - 1.0;
	return vec3( viewDepth * ( ndc + projection.zw ) * projection.xy, -viewDepth );
}

// The view pixel an occlusion texel stands for.
ivec2 OcclusionPixel( ivec2 texel ) {
	return min( texel * int( sourceInfo.w ), ivec2( viewInfo.xy ) - 1 );
}

// How the view depth changes from this pixel to the next one right and up,
// from the closer neighbour on each axis; zero beside nothing.
float AxisSlope( float centre, float before, float after ) {
	float back = before > 0.0 ? centre - before : 1.0e30;
	float ahead = after > 0.0 ? after - centre : 1.0e30;
	float slope = abs( back ) < abs( ahead ) ? back : ahead;
	return abs( slope ) < 1.0e29 ? clamp( slope, -1024.0, 1024.0 ) : 0.0;
}

vec2 DepthSlope( ivec2 pixel, float viewDepth ) {
	ivec2 last = ivec2( viewInfo.xy ) - 1;
	float left = pixel.x > 0 ? ViewDepthAt( pixel - ivec2( 1, 0 ) ) : -1.0;
	float right = pixel.x < last.x ? ViewDepthAt( pixel + ivec2( 1, 0 ) ) : -1.0;
	float down = pixel.y > 0 ? ViewDepthAt( pixel - ivec2( 0, 1 ) ) : -1.0;
	float up = pixel.y < last.y ? ViewDepthAt( pixel + ivec2( 0, 1 ) ) : -1.0;
	return vec2( AxisSlope( viewDepth, left, right ), AxisSlope( viewDepth, down, up ) );
}

// The normal of the depth buffer itself, for pixels the surface buffer does
// not cover.
vec3 DepthNormal( ivec2 pixel, float viewDepth ) {
	vec2 slope = DepthSlope( pixel, viewDepth );
	vec2 centre = vec2( pixel ) + 0.5;
	vec3 position = ViewPosition( centre, viewDepth );
	vec3 right = ViewPosition( centre + vec2( 1.0, 0.0 ), max( viewDepth + slope.x, 0.01 ) );
	vec3 up = ViewPosition( centre + vec2( 0.0, 1.0 ), max( viewDepth + slope.y, 0.01 ) );
	vec3 normal = SafeNormal( cross( right - position, up - position ), vec3( 0.0, 0.0, 1.0 ) );
	return dot( normal, position ) > 0.0 ? -normal : normal;
}

vec4 SurfaceAt( ivec2 pixel ) {
	ivec2 source = pixel + ivec2( sourceInfo.xy );
	if ( filterInfo.w > 0.5 ) {
		source.y = int( filterInfo.w ) - 1 - source.y;
	}
	return texelFetch( SurfaceMap, source, 0 );
}

float SurfaceKind( vec4 surface ) {
	return floor( surface.w + 0.125 );
}

// The shading normal of a world pixel, kept on the viewer's side.
vec3 WorldNormal( ivec2 pixel, float viewDepth, vec4 surface ) {
	float kind = SurfaceKind( surface );
	vec3 position = ViewPosition( vec2( pixel ) + 0.5, viewDepth );
	vec3 view = normalize( -position );
	vec3 normal;
	if ( kind > 0.5 && kind < 2.5 ) {
		normal = DecodeOctahedral( surface.xy );
		if ( frameInfo.w > 0.5 ) {
			// The buffer kept its own depth at pixel centres: at a silhouette it
			// can hold the other surface.
			vec3 depthNormal = DepthNormal( pixel, viewDepth );
			normal = dot( normal, depthNormal ) > 0.0 ? normal : depthNormal;
		}
	} else {
		normal = DepthNormal( pixel, viewDepth );
	}
	float facing = dot( normal, view );
	return facing < 0.02 ? normalize( normal + view * ( 0.02 - facing ) ) : normal;
}

float FinalDepthAt( ivec2 pixel ) {
	ivec2 source = pixel;
	if ( sourceInfo.z > 0.5 ) {
		source.y = int( sourceInfo.z ) - 1 - source.y;
	}
	return LinearizeDepth( texelFetch( FinalDepth, source, 0 ).x );
}

// A model the world snapshot leaves out, such as the view weapon, in front.
bool PixelIsForeground( ivec2 pixel, float viewDepth ) {
	float finalDepth = FinalDepthAt( pixel );
	return finalDepth > 0.0 && finalDepth + 1.0 < viewDepth;
}

float FilterRange() {
	return max( depthInfo.z, 1.0 ) * 1.04 + 2.0;
}

#if SURFACE_AO_MODE == SURFACE_AO_OCCLUSION

// The ordered-dither index (0..15) of a texel: every 4x4 window holds each
// index once, so the filter's tent averages all sixteen sample patterns.
float Bayer2( ivec2 cell ) {
	return 2.0 * abs( float( cell.x - cell.y ) ) + float( cell.y );
}

float PatternIndex( ivec2 texel ) {
	return 4.0 * Bayer2( texel & 1 ) + Bayer2( ( texel >> 1 ) & 1 );
}

// Abramowitz & Stegun 4.4.45.
float FastAcos( float x ) {
	float ax = min( abs( x ), 1.0 );
	float r = ( ( ( -0.0187293 * ax + 0.0742610 ) * ax - 0.2121144 ) * ax + 1.5707288 ) * sqrt( 1.0 - ax );
	return x >= 0.0 ? r : kPi - r;
}

float IntegrateArc( float h, float n, float cosN, float sinN ) {
	return 0.25 * ( -cos( 2.0 * h - n ) + cosN + 2.0 * h * sinN );
}

// The visible directions of one side of a slice: x along the slice, y along
// the view direction.
vec2 IntegrateBentArc( float h, float cosN, float sinN ) {
	float side = h < 0.0 ? -1.0 : 1.0;
	float cosine = cos( h );
	float sine = abs( sin( h ) );
	float sided = sinN * side;
	float sine3 = sine * sine * sine / 3.0;
	float cosine3 = cosine * cosine * cosine / 3.0;
	return vec2( side * ( cosN * sine3 + sided * ( cosine3 - cosine + 2.0 / 3.0 ) ),
		cosN * ( 1.0 / 3.0 - cosine3 ) + sided * sine3 );
}

void HorizonSample( ivec2 pixel, int level, vec3 centre, vec3 view, float low, inout float horizon ) {
	ivec2 cell = pixel >> level;
	float depth = texelFetch( LinearDepth, cell, level ).x;
	if ( depth < 0.0 || abs( depth + centre.z ) >= params.x ) {
		return;
	}
	vec3 delta = ViewPosition( ( vec2( cell ) + 0.5 ) * float( 1 << level ), depth ) - centre;
	float distanceSq = dot( delta, delta );
	if ( distanceSq < params.x * params.x && distanceSq > 1.0e-8 ) {
		float inverse = inversesqrt( distanceSq );
		float weight = clamp( ( params.x - distanceSq * inverse ) * 5.0 / max( params.x, 1.0e-5 ), 0.0, 1.0 );
		horizon = max( horizon, mix( low, dot( delta, view ) * inverse, weight ) );
	}
}

// Ground-truth ambient occlusion: one or two slices per texel, every step
// reading the pyramid level that matches its distance.
vec4 GroundTruthOcclusion( ivec2 pixel, vec3 centre, vec3 normal, float pattern ) {
	vec3 view = normalize( -centre );
	vec3 sliceX = SafeNormal( vec3( view.z, 0.0, -view.x ), vec3( 1.0, 0.0, 0.0 ) );
	vec3 sliceY = cross( view, sliceX );
	float sliceCount = params.y >= 24.0 ? 2.0 : 1.0;
	float stepCount = clamp( floor( params.y / ( 2.0 * sliceCount ) ), 2.0, 8.0 );
	float stepOffset = fract( ( mod( pattern * 7.0, 16.0 ) + 0.5 ) / 16.0 + frameInfo.x * 0.618034 );
	float viewDepth = -centre.z;
	float radiusPixels = clamp( params.x * depthInfo.w / max( viewDepth, 1.0 ), 2.0, 96.0 );
	vec2 pixelsPerUnit = 0.5 * viewInfo.xy / projection.xy;
	ivec2 last = ivec2( viewInfo.xy ) - 1;
	float phi = ( ( pattern + 0.5 + frameInfo.x ) / 16.0 ) / sliceCount * kPi;
	vec2 slice = vec2( cos( phi ), sin( phi ) );
	float visibility = 0.0;
	vec3 bent = vec3( 0.0 );
	for ( int i = 0; i < 2; ++i ) {
		if ( float( i ) >= sliceCount ) {
			break;
		}
		vec3 ortho = slice.x * sliceX + slice.y * sliceY;
		// Where centre + t * ortho moves on screen.
		vec2 direction = ( ortho.xy * viewDepth + centre.xy * ortho.z ) * pixelsPerUnit;
		float directionSq = dot( direction, direction );
		direction = directionSq > 1.0e-12 ? direction * inversesqrt( directionSq ) : vec2( 1.0, 0.0 );
		vec3 axis = cross( ortho, view );
		vec3 projected = normal - axis * dot( normal, axis );
		float projectedLength = length( projected );
		float cosine = clamp( dot( projected, view ) / max( projectedLength, 0.00001 ), -1.0, 1.0 );
		float n = ( dot( projected, ortho ) >= 0.0 ? 1.0 : -1.0 ) * FastAcos( cosine );
		float cosN = cos( n );
		float sinN = sin( n );
		float lowAhead = -sinN;
		float lowBehind = sinN;
		float ahead = lowAhead;
		float behind = lowBehind;
		for ( int j = 0; j < 8; ++j ) {
			if ( float( j ) >= stepCount ) {
				break;
			}
			float t = ( float( j ) + stepOffset ) / stepCount;
			float pixels = t * t * radiusPixels + 1.0;
			int level = int( clamp( floor( log2( pixels ) - bentInfo.w ), 0.0, params.w ) );
			ivec2 offset = ivec2( floor( direction * pixels + 0.5 ) );
			ivec2 a = pixel + offset;
			ivec2 b = pixel - offset;
			if ( a.x >= 0 && a.y >= 0 && a.x <= last.x && a.y <= last.y ) {
				HorizonSample( a, level, centre, view, lowAhead, ahead );
			}
			if ( b.x >= 0 && b.y >= 0 && b.x <= last.x && b.y <= last.y ) {
				HorizonSample( b, level, centre, view, lowBehind, behind );
			}
		}
		if ( ahead <= lowAhead && behind <= lowBehind ) {
			visibility += projectedLength * ( cosN + n * sinN );
		} else {
			float open1 = n + kHalfPi;
			float open0 = n - kHalfPi;
			float h1 = ahead > lowAhead ? n + clamp( FastAcos( ahead ) - n, -kHalfPi, kHalfPi ) : open1;
			float h0 = behind > lowBehind ? n + clamp( -FastAcos( behind ) - n, -kHalfPi, kHalfPi ) : open0;
			visibility += projectedLength * ( IntegrateArc( h0, n, cosN, sinN ) + IntegrateArc( h1, n, cosN, sinN ) );
			vec2 change = IntegrateBentArc( h0, cosN, sinN ) + IntegrateBentArc( h1, cosN, sinN )
				- IntegrateBentArc( open0, cosN, sinN ) - IntegrateBentArc( open1, cosN, sinN );
			bent += projectedLength * ( change.x * ortho + change.y * view );
		}
		slice = vec2( -slice.y, slice.x );
	}
	// One slice of a tilted surface can exceed 1; only the mean over slices is
	// 1, so the clamp waits for the filtered value.
	return vec4( clamp( visibility / sliceCount, 0.0, 2.0 ), bent / sliceCount );
}

// The brute-force reference: 256 cosine-weighted rays per pixel, 24 steps
// each through the full-size depth.
vec4 ReferenceOcclusion( vec3 centre, vec3 normal, float pattern ) {
	vec3 helper = abs( normal.z ) < 0.999 ? vec3( 0.0, 0.0, 1.0 ) : vec3( 1.0, 0.0, 0.0 );
	vec3 tangent = normalize( cross( normal, helper ) );
	vec3 bitangent = cross( normal, tangent );
	float rotation = ( pattern + 0.5 ) / 16.0;
	float visible = 0.0;
	vec3 blocked = vec3( 0.0 );
	for ( int ray = 0; ray < 256; ++ray ) {
		float u = ( float( ray ) + 0.5 ) / 256.0;
		float phi = fract( float( ray ) * 0.618033989 + rotation ) * 2.0 * kPi;
		float r = sqrt( u );
		vec3 direction = tangent * ( r * cos( phi ) ) + bitangent * ( r * sin( phi ) ) + normal * sqrt( max( 0.0, 1.0 - u ) );
		float hit = 0.0;
		for ( int i = 0; i < 24; ++i ) {
			vec3 position = centre + direction * ( params.x * ( float( i ) + 0.5 ) / 24.0 );
			if ( position.z > -0.01 ) {
				break;
			}
			vec2 ndc = position.xy / ( -position.z * projection.xy ) - projection.zw;
			vec2 st = ( ndc * 0.5 + 0.5 ) * viewInfo.xy;
			if ( st.x < 0.0 || st.y < 0.0 || st.x >= viewInfo.x || st.y >= viewInfo.y ) {
				break;
			}
			ivec2 cell = ivec2( st );
			float depth = ViewDepthAt( cell );
			if ( depth > 0.0 && -position.z > depth * 1.002 + 0.05
					&& length( ViewPosition( vec2( cell ) + 0.5, depth ) - centre ) < params.x ) {
				hit = 1.0;
				break;
			}
		}
		visible += 1.0 - hit;
		blocked += direction * hit;
	}
	return vec4( visible, -blocked ) / 256.0;
}

void main() {
	ivec2 texel = min( ivec2( gl_FragCoord.xy ), ivec2( viewInfo.zw ) - 1 );
	ivec2 pixel = OcclusionPixel( texel );
	float viewDepth = ViewDepthAt( pixel );
	float fadeEnd = max( depthInfo.z, 1.0 );
	float fade = 1.0 - smoothstep( fadeEnd * 0.5, fadeEnd, viewDepth );
	if ( !( viewDepth > 0.0 ) || !( fade > 0.0 ) || PixelIsForeground( pixel, viewDepth ) ) {
		SURFACE_AO_OUT = vec4( 1.0, 0.0, 0.0, 0.0 );
		return;
	}
	vec3 centre = ViewPosition( vec2( pixel ) + 0.5, viewDepth );
	vec3 normal = WorldNormal( pixel, viewDepth, SurfaceAt( pixel ) );
	float pattern = PatternIndex( texel );
	vec4 occlusion = params.z > 2.5 ? ReferenceOcclusion( centre, normal, pattern )
		: GroundTruthOcclusion( pixel, centre, normal, pattern );
	if ( !( occlusion.x >= 0.0 ) ) {
		occlusion = vec4( 1.0, 0.0, 0.0, 0.0 );
	}
	SURFACE_AO_OUT = vec4( mix( 1.0, occlusion.x, fade ), occlusion.yzw * fade );
}

#elif SURFACE_AO_MODE == SURFACE_AO_TEMPORAL

// Joins this frame's raw occlusion with the history of the surface each texel
// shows. Only world geometry and models that stand still reproject with the
// camera alone; every other surface starts over. History that no longer agrees
// with the frame around it (an occluder moved) is pulled to its range.
// Writes ( visibility, bent-normal change ) and ( view depth, normal, frames ).
void main() {
	ivec2 texel = min( ivec2( gl_FragCoord.xy ), ivec2( viewInfo.zw ) - 1 );
	ivec2 pixel = OcclusionPixel( texel );
	vec4 current = texelFetch( Occlusion, texel, 0 );
	float viewDepth = ViewDepthAt( pixel );
	if ( !( viewDepth > 0.0 ) || !( viewDepth < FilterRange() ) ) {
		SURFACE_AO_OUT = current;
		SURFACE_AO_OUT_INFO = vec4( -1.0, 0.0, 0.0, 0.0 );
		return;
	}
	vec4 surface = SurfaceAt( pixel );
	vec3 normal = WorldNormal( pixel, viewDepth, surface );
	float frames = 1.0;
	vec4 result = current;
	float kind = SurfaceKind( surface );
	if ( frameInfo.y > 0.5 && kind > 0.5 && kind < 1.5 ) {
		vec4 position = vec4( ViewPosition( vec2( pixel ) + 0.5, viewDepth ), 1.0 );
		vec3 previous = vec3( dot( reproject0, position ), dot( reproject1, position ), dot( reproject2, position ) );
		vec3 previousNormal = vec3( dot( reproject0.xyz, normal ), dot( reproject1.xyz, normal ), dot( reproject2.xyz, normal ) );
		if ( previous.z < -1.0 ) {
			vec2 ndc = previous.xy / ( -previous.z * previousProjection.xy ) - previousProjection.zw;
			vec2 st = ( ( ndc * 0.5 + 0.5 ) * viewInfo.xy - 0.5 ) / sourceInfo.w;
			vec2 base = floor( st );
			vec2 fraction = st - base;
			vec2 slope = abs( DepthSlope( pixel, viewDepth ) ) * sourceInfo.w;
			float tolerance = max( -previous.z * 0.01, 0.5 ) + slope.x + slope.y;
			vec4 history = vec4( 0.0 );
			float length = 0.0;
			float total = 0.0;
			for ( int i = 0; i < 4; ++i ) {
				ivec2 corner = ivec2( i & 1, i >> 1 );
				ivec2 source = ivec2( base ) + corner;
				if ( source.x < 0 || source.y < 0 || source.x >= int( viewInfo.z ) || source.y >= int( viewInfo.w ) ) {
					continue;
				}
				vec4 info = texelFetch( HistoryInfo, source, 0 );
				float weight = ( corner.x == 1 ? fraction.x : 1.0 - fraction.x ) * ( corner.y == 1 ? fraction.y : 1.0 - fraction.y );
				if ( info.x > 0.0 && abs( info.x + previous.z ) < tolerance
						&& dot( DecodeOctahedral( info.yz ), previousNormal ) > 0.85 ) {
					history += texelFetch( History, source, 0 ) * weight;
					length += info.w * weight;
					total += weight;
				}
			}
			if ( total > 0.05 ) {
				history /= total;
				length /= total;
				// The stored change is in last frame's eye space.
				history.yzw = reproject0.xyz * history.y + reproject1.xyz * history.z + reproject2.xyz * history.w;
				vec4 mean = vec4( 0.0 );
				vec4 square = vec4( 0.0 );
				ivec2 last = ivec2( viewInfo.zw ) - 1;
				for ( int y = -1; y <= 1; ++y ) {
					for ( int x = -1; x <= 1; ++x ) {
						vec4 value = texelFetch( Occlusion, clamp( texel + ivec2( x, y ), ivec2( 0 ), last ), 0 );
						mean += value;
						square += value * value;
					}
				}
				mean /= 9.0;
				vec4 spread = 1.5 * sqrt( max( square / 9.0 - mean * mean, vec4( 0.0 ) ) ) + vec4( 0.02 );
				history = clamp( history, mean - spread, mean + spread );
				frames = min( length + 1.0, frameInfo.z );
				result = mix( history, current, 1.0 / max( frames, 1.0 ) );
			}
		}
	}
	SURFACE_AO_OUT = result;
	SURFACE_AO_OUT_INFO = vec4( viewDepth, EncodeOctahedral( normal ), frames );
}

#elif SURFACE_AO_MODE == SURFACE_AO_FILTER

// One axis (filterInfo.xy) of a tent over five occlusion texels, weights 1/2,
// 1, 1, 1, 1/2: over both axes each of the sixteen patterns weighs the same.
// A tap counts as far as each surface's plane predicts the other's depth.
void main() {
	ivec2 texel = min( ivec2( gl_FragCoord.xy ), ivec2( viewInfo.zw ) - 1 );
	ivec2 pixel = OcclusionPixel( texel );
	vec4 centre = texelFetch( Occlusion, texel, 0 );
	float viewDepth = ViewDepthAt( pixel );
	if ( !( viewDepth > 0.0 ) || !( viewDepth < FilterRange() ) ) {
		SURFACE_AO_OUT = centre;
		return;
	}
	vec2 slope = DepthSlope( pixel, viewDepth );
	float invTolerance = 1.0 / max( viewDepth * 0.03, 1.0 );
	ivec2 axis = ivec2( filterInfo.xy );
	ivec2 last = ivec2( viewInfo.zw ) - 1;
	vec4 total = centre;
	float weightSum = 1.0;
	for ( int i = 0; i < 4; ++i ) {
		int along = i < 2 ? i - 2 : i - 1;
		ivec2 tapTexel = clamp( texel + axis * along, ivec2( 0 ), last );
		ivec2 tapPixel = OcclusionPixel( tapTexel );
		float tapDepth = ViewDepthAt( tapPixel );
		if ( tapDepth < 0.0 ) {
			continue;
		}
		float difference = abs( viewDepth + dot( slope, vec2( tapPixel - pixel ) ) - tapDepth );
		float weight = ( abs( along ) == 2 ? 0.5 : 1.0 ) * max( 0.0, 1.0 - difference * invTolerance );
		total += texelFetch( Occlusion, tapTexel, 0 ) * weight;
		weightSum += weight;
	}
	SURFACE_AO_OUT = total / weightSum;
}

#elif SURFACE_AO_MODE == SURFACE_AO_FIELD

// Classic surfaces bounce the light their occluders trap (glprogs/ssao.fs
// ClassicOcclusionFactor).
float ClassicOcclusionFactor( float ao ) {
	float x = bentInfo.y;
	if ( x <= 0.0 || ao >= 1.0 ) {
		return ao;
	}
	float v = clamp( ao, 0.0, 1.0 );
	return clamp( ( ( v * ( 2.0404 * x - 0.3324 ) + ( 0.6417 - 4.7951 * x ) ) * v + ( 2.7552 * x + 0.6903 ) ) * v, v, 1.0 );
}

// The occlusion of a view pixel: its own texel at full size, else the texels
// around it, bilinearly over those its own surface plane reaches.
vec4 ResolvedOcclusion( ivec2 pixel, float viewDepth ) {
	int scale = int( sourceInfo.w );
	ivec2 last = ivec2( viewInfo.zw ) - 1;
	ivec2 base = pixel / scale;
	ivec2 rest = pixel - base * scale;
	if ( rest.x == 0 && rest.y == 0 ) {
		return texelFetch( Occlusion, min( base, last ), 0 );
	}
	vec2 fraction = vec2( rest ) / float( scale );
	vec2 slope = DepthSlope( pixel, viewDepth );
	float invTolerance = 1.0 / max( viewDepth * 0.03, 1.0 );
	vec4 total = vec4( 0.0 );
	float weightSum = 0.0;
	vec4 closest = vec4( 1.0, 0.0, 0.0, 0.0 );
	float closestDifference = 1.0e30;
	for ( int i = 0; i < 4; ++i ) {
		ivec2 corner = ivec2( i & 1, i >> 1 );
		float weight = ( corner.x == 1 ? fraction.x : 1.0 - fraction.x ) * ( corner.y == 1 ? fraction.y : 1.0 - fraction.y );
		if ( weight <= 0.0 ) {
			continue;
		}
		ivec2 texel = min( base + corner, last );
		ivec2 tapPixel = OcclusionPixel( texel );
		float tapDepth = ViewDepthAt( tapPixel );
		if ( tapDepth < 0.0 ) {
			continue;
		}
		vec4 tap = texelFetch( Occlusion, texel, 0 );
		float difference = abs( viewDepth + dot( slope, vec2( tapPixel - pixel ) ) - tapDepth );
		weight *= max( 0.0, 1.0 - difference * invTolerance );
		total += tap * weight;
		weightSum += weight;
		if ( difference < closestDifference ) {
			closestDifference = difference;
			closest = tap;
		}
	}
	return weightSum > 0.0 ? total / weightSum : closest;
}

// r: occlusion of indirect light. g: the factor the finished frame's classic
// surfaces are multiplied with, 1 on native PBR. b: 0 where no world surface
// is, else 1 + the first half of the bent normal. a: the second half, or 2
// where the pixel has none. The bent normal is a world direction,
// octahedral, each half stored as 0..1.
void main() {
	ivec2 pixel = ivec2( gl_FragCoord.xy ) - ivec2( sourceInfo.xy );
	if ( pixel.x < 0 || pixel.y < 0 || pixel.x >= int( viewInfo.x ) || pixel.y >= int( viewInfo.y ) ) {
		SURFACE_AO_OUT = vec4( 1.0, 1.0, 0.0, 2.0 );
		return;
	}
	float viewDepth = ViewDepthAt( pixel );
	if ( viewDepth < 0.0 ) {
		SURFACE_AO_OUT = vec4( 1.0, 1.0, 0.0, 2.0 );
		return;
	}
	float finalDepth = FinalDepthAt( pixel );
	if ( finalDepth > 0.0 && finalDepth + 1.0 < viewDepth ) {
		SURFACE_AO_OUT = vec4( 1.0, 1.0, 1.0, 2.0 );
		return;
	}
	vec4 occlusion = vec4( 1.0, 0.0, 0.0, 0.0 );
	if ( viewDepth < depthInfo.z ) {
		occlusion = ResolvedOcclusion( pixel, viewDepth );
	}
	float ao = clamp( occlusion.x, 0.0, 1.0 );
	bool classic = true;
	if ( bentInfo.z > 0.5 ) {
		ivec2 source = pixel;
		if ( sourceInfo.z > 0.5 ) {
			source.y = int( sourceInfo.z ) - 1 - source.y;
		}
		float classicDepth = LinearizeDepth( texelFetch( ClassicDepth, source, 0 ).x );
		classic = classicDepth > 0.0 && !( finalDepth > 0.0 && finalDepth + 1.0 < classicDepth );
	}
	vec2 bent = vec2( 0.0, 2.0 );
	if ( bentInfo.x > 0.0 ) {
		vec3 normal = WorldNormal( pixel, viewDepth, SurfaceAt( pixel ) );
		vec3 direction = SafeNormal( kOpenBentLength * normal + bentInfo.x * occlusion.yzw, normal );
		vec3 world = vec3( dot( viewToWorld0.xyz, direction ), dot( viewToWorld1.xyz, direction ), dot( viewToWorld2.xyz, direction ) );
		bent = clamp( EncodeOctahedral( normalize( world ) ) * 0.5 + 0.5, 0.0, 1.0 );
	}
	SURFACE_AO_OUT = vec4( bentInfo.z < -0.5 ? 1.0 : ao, classic ? ClassicOcclusionFactor( ao ) : 1.0, 1.0 + bent.x, bent.y );
}

#elif SURFACE_AO_MODE == SURFACE_AO_DEBUG

// r_surfaceBufferDebug. Occlusion is the finished field here.
void main() {
	ivec2 pixel = ivec2( gl_FragCoord.xy - filterInfo.xy );
	if ( filterInfo.z < 0.0 ) {
		pixel.y = int( viewInfo.y ) - 1 - pixel.y;
	}
	float show = abs( filterInfo.z );
	vec4 surface = SurfaceAt( pixel );
	vec4 field = texelFetch( Occlusion, pixel + ivec2( sourceInfo.xy ), 0 );
	float kind = SurfaceKind( surface );
	vec3 color = vec3( 0.0 );
	if ( show < 1.5 ) {
		color = kind > 0.5 ? DecodeOctahedral( surface.xy ) * 0.5 + 0.5 : vec3( 0.0 );
	} else if ( show < 2.5 ) {
		color = vec3( kind > 0.5 ? surface.z : 0.0 );
	} else if ( show < 3.5 ) {
		color = vec3( kind > 0.5 ? ( surface.w - kind ) * 2.0 : 0.0 );
	} else if ( show < 4.5 ) {
		color = kind < 0.5 ? vec3( 0.0 ) : kind < 1.5 ? vec3( 0.0, 1.0, 0.0 ) : kind < 2.5 ? vec3( 0.0, 0.0, 1.0 ) : vec3( 1.0, 0.0, 0.0 );
	} else if ( show < 5.5 ) {
		color = field.b > 0.5 && field.a < 1.5 ? DecodeOctahedral( vec2( field.b - 1.0, field.a ) * 2.0 - 1.0 ) * 0.5 + 0.5 : vec3( 0.0 );
	} else if ( show < 6.5 ) {
		color = vec3( field.b > 0.5 ? field.r : 1.0 );
	} else {
		int level = int( min( show - 7.0, params.w ) );
		float depth = texelFetch( LinearDepth, pixel >> level, level ).x;
		color = depth > 0.0 ? vec3( fract( depth / 64.0 ), clamp( depth / 1024.0, 0.0, 1.0 ), float( level ) * 0.25 ) : vec3( 0.0 );
	}
	SURFACE_AO_OUT = vec4( color, 1.0 );
}

#endif
#endif
// [/surface-ao-body]
