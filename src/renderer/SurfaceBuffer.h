// Copyright (C) 2026 DarkMatter Productions
#ifndef OPENQ4_SURFACE_BUFFER_H
#define OPENQ4_SURFACE_BUFFER_H

// The opt-in surface buffer (REN-23): view-space bump normal, roughness and
// metalness of every opaque surface, drawn right after a main view's depth
// prepass. SurfaceBufferCore.h describes the texel; docs/dev/surface-buffer.md
// the passes and how to add a consumer. Include after tr_local.h.

#include "SurfaceBufferCore.h"

extern idCVar r_surfaceBuffer;			// allow the buffer; it exists only while a consumer asks
extern idCVar r_surfaceBufferMerge;		// Vulkan: fill it inside the depth prepass where that is possible
extern idCVar r_surfaceBufferDebug;		// show one of its inputs
extern idCVar r_gtaoDepthMips;			// march the prefiltered depth levels
extern idCVar r_gtaoBentNormals;		// how far ambient lookups follow the bent normal, 0 off
extern idCVar r_gtaoTemporal;			// accumulate GTAO over frames

// The surfaceConsumer_t bits that ask for the buffer in this view. A new
// consumer adds its test here and nowhere else.
int			R_SurfaceBuffer_Consumers( const viewDef_t *viewDef );
// surfaceDecline_t: why this view draws without the buffer, before any
// backend limit. Everything falls back to what the renderer does without it.
int			R_SurfaceBuffer_Decline( const viewDef_t *viewDef );

// One draw of a surface into the buffer.
typedef struct surfaceBufferDraw_s {
	idImage *	bump;
	idImage *	specular;			// or the packed / roughness map
	idImage *	alpha;
	idImage *	blendBump;
	idImage *	blendSpecular;
	idImage *	metallic;
	openq4::surface_buffer::surfaceBlock_t block;
} surfaceBufferDraw_t;

// Whether the depth prepass draws this surface.
bool		R_SurfaceBuffer_InPrepass( const drawSurf_t *surf );
// Whether the buffer also holds it: not sky, a GUI, a subview or an effect.
bool		R_SurfaceBuffer_Draws( const drawSurf_t *surf );
// The material of a draw. nativePBR: the backend lights the surface with its
// PBR owner, so its PBR maps apply. A surface the buffer does not hold gets
// kind SURFACE_KIND_NONE, which only hides what is behind it.
void		R_SurfaceBuffer_Material( const drawSurf_t *surf, bool nativePBR, surfaceBufferDraw_t &draw );
// The next alpha-tested stage from `stage` on whose coverage the prepass drew,
// written into the draw. SURFACE_ALPHA_SOLID when no stage in effect tests
// alpha: the prepass drew the surface whole. SURFACE_ALPHA_EMPTY when those
// that do are invisible: it drew nothing. pbrAlbedo replaces the stage's image
// where the prepass masked with it; inclusive: that mask keeps the reference
// value itself.
static const int SURFACE_ALPHA_SOLID = -1;
static const int SURFACE_ALPHA_EMPTY = -2;
int			R_SurfaceBuffer_AlphaStage( const drawSurf_t *surf, int stage, idImage *pbrAlbedo, bool inclusive,
				surfaceBufferDraw_t &draw );
// The polygon offset the prepass drew the surface with, or its alpha-tested
// stage (-1 for none); false when it had none.
bool		R_SurfaceBuffer_PolygonOffset( const drawSurf_t *surf, int stage, float &units );

// Call once per view that has the buffer, before its first
// R_SurfaceBuffer_Material: finds which entities moved since the last one.
void		R_SurfaceBuffer_BeginView( const viewDef_t *viewDef, int frame );

// The uniforms of every occlusion pass except the two each owner fills for its
// own images (sourceInfo.xyz) and per pass (filterInfo).
void		R_SurfaceBuffer_OcclusionBlock( const viewDef_t *viewDef, int viewWidth, int viewHeight,
				openq4::surface_buffer::occlusionBlock_t &block );
// Size of the occlusion target.
void		R_SurfaceBuffer_OcclusionExtent( int viewWidth, int viewHeight, int &width, int &height );

// The camera half of the occlusion history. Begin fills frameInfo.yz,
// reproject and previousProjection and tells whether last frame's textures
// (generation: a number the owner changes when it creates them) may be read;
// End records this frame.
static const int SURFACE_HISTORY_SLOTS = 2;	// viewDef_t::temporalHistorySlot
const char *R_SurfaceBuffer_HistoryDecline( const viewDef_t *viewDef );	// NULL when the view keeps one
bool		R_SurfaceBuffer_BeginHistory( const viewDef_t *viewDef, int frame, int generation,
				openq4::surface_buffer::occlusionBlock_t &block );
void		R_SurfaceBuffer_EndHistory( const viewDef_t *viewDef, int frame, int generation,
				const openq4::surface_buffer::occlusionBlock_t &block );
void		R_SurfaceBuffer_ResetHistory( void );

// The images both owners draw into. They exist only while the buffer is used.
typedef struct surfaceBufferTarget_s {
	idImage *			image;
	idRenderTexture *	target;
} surfaceBufferTarget_t;

typedef struct surfaceBufferImages_s {
	surfaceBufferTarget_t surface;				// its target is made for one depth image
	idImage *			ownDepth;
	const idImage *		boundDepth;
	surfaceBufferTarget_t occlusion;
	surfaceBufferTarget_t filter;
	idImage *			history[SURFACE_HISTORY_SLOTS][2][2];	// ping-pong of { value, info }
	idRenderTexture *	historyTargets[SURFACE_HISTORY_SLOTS][2];
	int					historyWrite[SURFACE_HISTORY_SLOTS];
	int					historyGeneration;		// changes whenever a history image is made anew
	bool				allocated;
} surfaceBufferImages_t;

bool		R_SurfaceBuffer_EnsureTarget( surfaceBufferImages_t &images, surfaceBufferTarget_t &target, const char *name, int width, int height );
// The surface image over sceneDepth, or with NULL over a depth of its own.
bool		R_SurfaceBuffer_EnsureSurface( surfaceBufferImages_t &images, idImage *sceneDepth, int width, int height );
// The surface image alone, for an owner that binds it beside attachments no
// render texture describes.
bool		R_SurfaceBuffer_EnsureSurfaceImage( surfaceBufferImages_t &images, int width, int height );
bool		R_SurfaceBuffer_EnsureHistory( surfaceBufferImages_t &images, int slot, int width, int height );
void		R_SurfaceBuffer_FreeHistory( surfaceBufferImages_t &images );
void		R_SurfaceBuffer_FreeImages( surfaceBufferImages_t &images );
// The same once the image manager may have deleted the images.
void		R_SurfaceBuffer_ForgetImages( surfaceBufferImages_t &images );

// What surfaceBufferInfo prints.
typedef struct surfaceBufferStatus_s {
	const char *backend;
	int			decline;			// surfaceDecline_t
	int			consumers;
	int			targetWidth, targetHeight;
	int			viewWidth, viewHeight;
	int			surfaces;			// drawn into the buffer
	int			moving;
	int			nativePBR;
	bool		merged;				// filled inside the depth prepass
	bool		ownDepth;			// tested against its own depth, not the scene's
	bool		occlusion;			// GTAO read it
	bool		bent;				// ambient lookups follow its bent normals
	int			occlusionWidth, occlusionHeight;
	int			depthLevels;
	const char *history;			// "on", "started", "off" or why not
	size_t		bytes;
} surfaceBufferStatus_t;

void		R_SurfaceBuffer_Report( const surfaceBufferStatus_t &status );
void		R_SurfaceBuffer_Info_f( const idCmdArgs &args );

// What a pass outside the owner reads. The view starts at originX, originY,
// counted from the bottom row, which is the image's last one with topDown.
typedef struct surfaceBufferView_s {
	idImage *	surface;			// SurfaceBufferCore.h texel
	bool		topDown;			// Vulkan, where the scene draws like the window
	int			originX, originY;
	int			viewWidth, viewHeight;
	int			targetWidth, targetHeight;
} surfaceBufferView_t;

// ---- the OpenGL owner, draw_surfacebuffer.cpp; Vulkan's is vk_SurfaceBuffer.h

bool		RB_SurfaceBuffer_Get( const viewDef_t *viewDef, surfaceBufferView_t &out );
unsigned int RB_SurfaceBuffer_LinearDepth( const viewDef_t *viewDef, int &levels );	// R32F view depth, -1 for none; 0 when not built
void		RB_SurfaceBuffer_Shutdown( void );

#endif
