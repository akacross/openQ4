#include "src/renderer/SurfaceBufferCore.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>

using namespace openq4::surface_buffer;

static int g_failures = 0;

#define CHECK( cond, msg ) do { \
	if ( !( cond ) ) { \
		std::fprintf( stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, msg ); \
		g_failures++; \
	} \
} while ( 0 )

// The precision an RGBA16F texel keeps of a value.
static float ThroughHalf( float value ) {
	if ( value == 0.0f ) {
		return 0.0f;
	}
	int exponent = 0;
	const float mantissa = std::frexp( value, &exponent );
	const float steps = 2048.0f;
	return std::ldexp( std::floor( mantissa * steps + 0.5f ) / steps, exponent );
}

static void TestTexel() {
	float worst = 1.0f;
	for ( int i = 0; i < 4096; i++ ) {
		const float z = 1.0f - ( 2.0f * i + 1.0f ) / 4096.0f;
		const float r = std::sqrt( 1.0f - z * z );
		const float phi = i * 2.39996323f;
		const float normal[3] = { r * std::cos( phi ), r * std::sin( phi ), z };
		float encoded[2], decoded[3];
		EncodeOctahedral( normal, encoded );
		CHECK( std::fabs( encoded[0] ) <= 1.0f && std::fabs( encoded[1] ) <= 1.0f, "the octahedral pair stays in [-1, 1]" );
		encoded[0] = ThroughHalf( encoded[0] );
		encoded[1] = ThroughHalf( encoded[1] );
		DecodeOctahedral( encoded, decoded );
		const float cosine = Dot( normal, decoded );
		worst = cosine < worst ? cosine : worst;
	}
	CHECK( worst > 0.999998f, "a stored normal keeps its direction to a tenth of a degree" );
	const float zero[2] = { 0.0f, 0.0f };
	float up[3];
	DecodeOctahedral( zero, up );
	CHECK( up[2] == 1.0f, "the zero pair faces the viewer" );

	for ( int kind = SURFACE_KIND_STATIC; kind <= SURFACE_KIND_WEAPON; kind++ ) {
		for ( int i = 0; i <= 100; i++ ) {
			int readKind = -1;
			float metalness = -1.0f;
			DecodeKind( ThroughHalf( EncodeKind( kind, i * 0.01f ) ), readKind, metalness );
			CHECK( readKind == kind, "the kind survives the texel" );
			CHECK( std::fabs( metalness - i * 0.01f ) < 0.003f, "the metalness survives the texel" );
		}
	}
	int kind = -1;
	float metalness = -1.0f;
	DecodeKind( EncodeKind( SURFACE_KIND_NONE, 1.0f ), kind, metalness );
	CHECK( kind == SURFACE_KIND_NONE && metalness == 0.0f, "an empty texel has neither kind nor metalness" );
}

static void TestClassicResponse() {
	classicMaterial_t material = { false, false, false, 0.0f };
	float roughness, metalness;
	ClassicResponse( material, roughness, metalness );
	CHECK( roughness == 0.72f && metalness == 0.0f, "a plain classic material is rough and dielectric" );
	material.metal = true;
	ClassicResponse( material, roughness, metalness );
	CHECK( roughness == 0.34f && metalness == 0.12f, "a metal surface type is smoother" );
	material.mirror = true;
	ClassicResponse( material, roughness, metalness );
	CHECK( roughness == SURFACE_MIN_ROUGHNESS && metalness == 1.0f, "a mirror is a mirror" );
	material.mirror = material.metal = false;
	material.specularStage = true;
	float previous = 2.0f;
	for ( int i = 0; i <= 40; i++ ) {
		material.specularLuminance = i * 0.1f;
		ClassicResponse( material, roughness, metalness );
		CHECK( roughness <= previous && roughness >= 0.24f && roughness <= 0.88f, "a brighter specular stage is never rougher" );
		previous = roughness;
	}
	CHECK( ClassicRoughness( 0.2f, 4.0f ) == 0.12f && ClassicRoughness( 0.5f, 0.0f ) == 0.5f, "the specular texel lowers the roughness to its floor" );
}

static void TestPyramid() {
	const float flat[4] = { 100.0f, 100.0f, 100.0f, 100.0f };
	CHECK( std::fabs( FilterDepthBlock( flat, 48.0f ) - 100.0f ) < 1.0e-4f, "a flat block keeps its depth" );
	const float none[4] = { -1.0f, -1.0f, -1.0f, -1.0f };
	CHECK( FilterDepthBlock( none, 48.0f ) < 0.0f, "a block without a surface stays empty" );
	const float one[4] = { -1.0f, 70.0f, -1.0f, -1.0f };
	CHECK( std::fabs( FilterDepthBlock( one, 48.0f ) - 70.0f ) < 1.0e-4f, "a single texel stands for its block" );
	const float edge[4] = { 100.0f, 100.0f, 900.0f, 900.0f };
	CHECK( std::fabs( FilterDepthBlock( edge, 48.0f ) - 100.0f ) < 1.0e-3f, "an edge keeps its foreground" );

	// A plane through the block: 1 / depth is linear on screen.
	const float plane[4] = { 1.0f / 0.0100f, 1.0f / 0.0101f, 1.0f / 0.0102f, 1.0f / 0.0103f };
	const float centre = 1.0f / 0.01015f;
	CHECK( std::fabs( FilterDepthBlock( plane, 1.0e6f ) - centre ) < 0.001f, "a plane keeps its depth at the block's centre" );

	CHECK( SampleLevel( 1.0f, 3.0f, 4 ) == 0 && SampleLevel( 0.0f, 3.0f, 4 ) == 0, "near samples read the full size" );
	CHECK( SampleLevel( 96.0f, 3.0f, 0 ) == 0, "without levels every sample reads the full size" );
	int previous = 0;
	for ( int pixels = 1; pixels < 4096; pixels++ ) {
		const int level = SampleLevel( (float)pixels, 3.0f, SURFACE_DEPTH_MIPS );
		CHECK( level >= previous && level <= SURFACE_DEPTH_MIPS, "the level never falls with distance" );
		CHECK( level == 0 || ( 1 << level ) * 8 <= pixels, "a texel stays small beside its distance" );
		previous = level;
	}
	for ( int extent = 1; extent < 200; extent++ ) {
		const int allocated = PyramidExtent( extent );
		CHECK( allocated >= extent && allocated % 16 == 0, "the allocation holds whole coarsest texels" );
		for ( int level = 0; level <= SURFACE_DEPTH_MIPS; level++ ) {
			CHECK( LevelExtent( extent, level ) <= allocated >> level, "every level of the view fits its allocation" );
			CHECK( ( extent - 1 ) >> level < LevelExtent( extent, level ), "the last pixel's texel exists on every level" );
		}
	}
}

static void TestArcs() {
	const int steps = 20000;
	for ( int tilt = -8; tilt <= 8; tilt++ ) {
		const float n = tilt * 0.17f;
		for ( int horizon = -9; horizon <= 9; horizon++ ) {
			const float h = Clamp( horizon * 0.17f, n - SURFACE_PI * 0.5f, n + SURFACE_PI * 0.5f );
			if ( h == 0.0f || ( h > 0.0f ) != ( horizon > 0 ) ) {
				continue;
			}
			double visible = 0.0, along = 0.0, view = 0.0;
			const double width = h / steps;
			for ( int i = 0; i < steps; i++ ) {
				const double angle = ( i + 0.5 ) * width;
				const double weight = std::cos( angle - n ) * std::fabs( std::sin( angle ) ) * std::fabs( width );
				visible += weight;
				along += std::sin( angle ) * weight;
				view += std::cos( angle ) * weight;
			}
			float alongSlice, alongView;
			IntegrateBentArc( h, n, alongSlice, alongView );
			CHECK( std::fabs( IntegrateArc( h, n ) - visible ) < 1.0e-4, "the visibility integral matches quadrature" );
			CHECK( std::fabs( alongSlice - along ) < 1.0e-4 && std::fabs( alongView - view ) < 1.0e-4, "the bent integral matches quadrature" );
		}
	}

	// All slices of an open hemisphere: the mean direction is 2/3 of the normal.
	for ( int tilt = 0; tilt < 8; tilt++ ) {
		const float angle = tilt * 0.17f;
		const float normal[3] = { std::sin( angle ), 0.0f, std::cos( angle ) };
		double visibility = 0.0;
		double bent[3] = { 0.0, 0.0, 0.0 };
		const int slices = 720;
		for ( int i = 0; i < slices; i++ ) {
			const float phi = ( i + 0.5f ) * SURFACE_PI / slices;
			const float ortho[3] = { std::cos( phi ), std::sin( phi ), 0.0f };
			const float across = normal[0] * ortho[0] + normal[1] * ortho[1];
			const float length = std::sqrt( across * across + normal[2] * normal[2] );
			const float n = std::atan2( across, normal[2] );
			float ahead[2], behind[2];
			IntegrateBentArc( n + SURFACE_PI * 0.5f, n, ahead[0], ahead[1] );
			IntegrateBentArc( n - SURFACE_PI * 0.5f, n, behind[0], behind[1] );
			visibility += length * ( IntegrateArc( n + SURFACE_PI * 0.5f, n ) + IntegrateArc( n - SURFACE_PI * 0.5f, n ) );
			bent[0] += length * ( ahead[0] + behind[0] ) * ortho[0];
			bent[1] += length * ( ahead[0] + behind[0] ) * ortho[1];
			bent[2] += length * ( ahead[1] + behind[1] );
		}
		CHECK( std::fabs( visibility / slices - 1.0 ) < 1.0e-3, "an open surface is fully visible" );
		for ( int c = 0; c < 3; c++ ) {
			CHECK( std::fabs( bent[c] / slices - SURFACE_OPEN_BENT_LENGTH * normal[c] ) < 1.0e-3, "an open surface bends nowhere" );
		}
	}
}

static void TestHistory() {
	CHECK( HistoryMatches( 100.0f, 100.2f, 0.0f, 0.99f ), "the same surface matches" );
	CHECK( !HistoryMatches( -1.0f, 100.0f, 1.0e6f, 1.0f ), "an empty texel never matches" );
	CHECK( !HistoryMatches( 90.0f, 100.0f, 0.0f, 1.0f ), "another depth is another surface" );
	CHECK( HistoryMatches( 90.0f, 100.0f, 12.0f, 1.0f ), "a grazing surface may step in depth" );
	CHECK( !HistoryMatches( 100.0f, 100.0f, 0.0f, 0.5f ), "another normal is another surface" );
	CHECK( CurrentFrameWeight( 0.0f, 8.0f ) == 1.0f, "a new surface starts from its own frame" );
	CHECK( CurrentFrameWeight( 3.0f, 8.0f ) == 0.25f && CurrentFrameWeight( 100.0f, 8.0f ) == 0.125f, "the mean runs to its longest history" );
}

static void TestReport() {
	for ( int i = 0; i < SURFACE_DECLINE_COUNT; i++ ) {
		CHECK( DeclineName( i ) != nullptr && DeclineName( i )[0] != '\0', "every reason has a name" );
		for ( int j = 0; j < i; j++ ) {
			CHECK( std::strcmp( DeclineName( i ), DeclineName( j ) ) != 0, "every reason has its own name" );
		}
	}
	CHECK( std::strcmp( DeclineName( -1 ), "unknown" ) == 0, "a bad reason does not read past the table" );
	const size_t plain = MemoryEstimate( 1920, 1080, 1920, 1080, false, true, false );
	// The surface image, five depth levels of 1920x1088 down, two half-size occlusion images.
	CHECK( plain == (size_t)16588800 + 11130240 + 8294400, "1080p with half-size occlusion is 36 MB" );
	CHECK( MemoryEstimate( 1920, 1080, 1920, 1080, true, false, true ) > plain, "options add to the estimate" );
}

int main() {
	TestTexel();
	TestClassicResponse();
	TestPyramid();
	TestArcs();
	TestHistory();
	TestReport();
	if ( g_failures != 0 ) {
		std::fprintf( stderr, "%d surface buffer core checks failed\n", g_failures );
		return 1;
	}
	std::printf( "surface buffer core: all checks passed\n" );
	return 0;
}
