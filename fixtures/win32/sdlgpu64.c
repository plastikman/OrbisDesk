/* SPDX-License-Identifier: LGPL-2.1-or-later
 * OrbisDesk: SDL3's GPU API as Virtua Fighter 3 Recomp's start-up check uses it (src/gpu/r3d_gpu.cpp of
 * mr-finster/vf3-recomp: R3dGpu::init, make_targets, render, read_output), once on Direct3D 12 (the d3d12.dll
 * beside SDL3.dll: vkd3d-proton for VF3) and once on Vulkan. Every step prints its result and SDL_GetError().
 *
 * Part 1, without shaders: SDL's "gpu" renderer on a window, its device, the six render targets, the
 * vertex/storage buffers, an upload transfer buffer mapped and filled, clear-only render passes (the output
 * cleared white), submitted; a download of the output with a fence, map, count.
 *
 * Part 2, VF3's own probe (its main.cpp draws_3d): VF3's compiled shaders (its r3d.hlsl through DXC, read from
 * files, see below), its ten pipelines, its sampler and texture RAM buffer; one white untextured, unlit polygon
 * (two triangles) as R3dGpu::render() draws it: the uploads (vertices, draws, viewports, the whole 8 MiB texture
 * RAM), the fog pass (three layers cleared), the opaque pass (base, t1, t2 kept, odepth cleared, depth and stencil
 * cleared to 0, GREATER_OR_EQUAL), the layers put together into the RGBA8 output (FS_OUT), submitted; then the
 * output downloaded as read_output() does. VF3 decides "no 3D on the GPU" when fewer than 1% of the output's pixels
 * are drawn. base (RGBA16F) and odepth (R32F) are downloaded too, so a failure says which pass lost the polygon.
 * The shaders are VF3's, not OrbisDesk's: they are not in this repository. sdlgpu64 reads them from
 * <shader folder>\NAME.spv (Vulkan) or NAME.dxil (Direct3D 12) for NAME in vs_poly fs_opq fs_tr fs_opq_q fs_tr_q
 * vs_quad fs_fog fs_out; without them part 2 is skipped.
 *
 * Usage: sdlgpu64.exe [folder with SDL3.dll [shader folder]]
 *   (defaults: this program's folder, and its sdlgpu64-vf3 folder). Writes sdlgpu64.txt beside this program.
 * SDL3 is loaded at run time: no import library needed. Built for Linux too (tests/test_sdlgpu_host.py: the same
 * code on Lavapipe), where the folder holds libSDL3.so.0. */
#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#include <limits.h>
#include <unistd.h>
#define MAX_PATH PATH_MAX
#endif
#include <math.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <SDL3/SDL.h>

#ifdef _WIN32
#define SEP "\\"
#else
#define SEP "/"
#endif

static FILE *out;

static void say( const char *format, ... )
{
    va_list args;
    va_start( args, format );
    vprintf( format, args );
    va_end( args );
    fflush( stdout );
    if (out)
    {
        va_start( args, format );
        vfprintf( out, format, args );
        va_end( args );
        fflush( out );
    }
}

#define SDL_FUNCTIONS \
    FN(SDL_Init) FN(SDL_Quit) FN(SDL_GetError) FN(SDL_ClearError) FN(SDL_SetHint) FN(SDL_ResetHint) FN(SDL_GetVersion) \
    FN(SDL_CreateWindow) FN(SDL_DestroyWindow) FN(SDL_CreateRenderer) FN(SDL_DestroyRenderer) \
    FN(SDL_GetGPURendererDevice) FN(SDL_GetGPUDeviceDriver) FN(SDL_GetGPUShaderFormats) FN(SDL_GPUTextureSupportsFormat) \
    FN(SDL_CreateGPUTexture) FN(SDL_ReleaseGPUTexture) FN(SDL_CreateGPUBuffer) FN(SDL_ReleaseGPUBuffer) \
    FN(SDL_CreateGPUTransferBuffer) FN(SDL_ReleaseGPUTransferBuffer) FN(SDL_MapGPUTransferBuffer) \
    FN(SDL_UnmapGPUTransferBuffer) FN(SDL_AcquireGPUCommandBuffer) FN(SDL_BeginGPUCopyPass) FN(SDL_EndGPUCopyPass) \
    FN(SDL_UploadToGPUBuffer) FN(SDL_DownloadFromGPUTexture) FN(SDL_BeginGPURenderPass) FN(SDL_EndGPURenderPass) \
    FN(SDL_SubmitGPUCommandBuffer) FN(SDL_SubmitGPUCommandBufferAndAcquireFence) FN(SDL_WaitForGPUFences) \
    FN(SDL_ReleaseGPUFence) FN(SDL_WaitForGPUIdle) \
    FN(SDL_CreateGPUShader) FN(SDL_ReleaseGPUShader) FN(SDL_CreateGPUGraphicsPipeline) FN(SDL_ReleaseGPUGraphicsPipeline) \
    FN(SDL_CreateGPUSampler) FN(SDL_ReleaseGPUSampler) FN(SDL_BindGPUGraphicsPipeline) FN(SDL_BindGPUFragmentSamplers) \
    FN(SDL_BindGPUFragmentStorageBuffers) FN(SDL_BindGPUVertexBuffers) FN(SDL_PushGPUVertexUniformData) \
    FN(SDL_PushGPUFragmentUniformData) FN(SDL_SetGPUStencilReference) FN(SDL_SetGPUViewport) FN(SDL_SetGPUScissor) \
    FN(SDL_DrawGPUPrimitives) FN(SDL_CreateGPUDevice) FN(SDL_DestroyGPUDevice)

#define FN(name) static __typeof__(name) *p_##name;
SDL_FUNCTIONS
#undef FN

static int load( const char *folder )
{
    char path[MAX_PATH + 32];
#ifdef _WIN32
    HMODULE sdl;
    snprintf( path, sizeof(path), "%s\\SDL3.dll", folder );
    /* SDL loads d3d12.dll by name later: the game's folder first, as when the game itself runs */
    SetDllDirectoryA( folder );
    if (!(sdl = LoadLibraryExA( path, NULL, LOAD_WITH_ALTERED_SEARCH_PATH )))
    {
        say( "LoadLibrary %s failed, error %lu\n", path, GetLastError() );
        return 0;
    }
#define SYM(name) (void *)GetProcAddress( sdl, name )
#else
    void *sdl;
    snprintf( path, sizeof(path), "%s/libSDL3.so.0", folder );
    if (!(sdl = dlopen( path, RTLD_NOW )))
    {
        say( "dlopen %s failed: %s\n", path, dlerror() );
        return 0;
    }
#define SYM(name) dlsym( sdl, name )
#endif
#define FN(name) if (!(p_##name = (__typeof__(name) *)SYM( #name ))) { say( "%s has no %s\n", path, #name ); return 0; }
    SDL_FUNCTIONS
#undef FN
#undef SYM
    {
        int v = p_SDL_GetVersion();
        say( "SDL3 %s, version %d.%d.%d\n", path, SDL_VERSIONNUM_MAJOR(v), SDL_VERSIONNUM_MINOR(v), SDL_VERSIONNUM_MICRO(v) );
    }
    return 1;
}

/* a step: its result and SDL's error when it failed */
#define STEP(ok, what) do { int ok_ = (ok); say( "  %-44s %s%s\n", what, ok_ ? "ok" : "FAILED: ", ok_ ? "" : p_SDL_GetError() ); if (!ok_) failed++; } while (0)

enum { W = 992, H = 768 };  /* VF3's 496x384 picture at 2x */
enum { TX_BASE, TX_T1, TX_T2, TX_ODEPTH, TX_DS, TX_OUT, TX_NTEX };
enum { VBUF, DBUF, PBUF, TEXRAM, NBUF };
#define TEXRAM_SIZE (2048u * 2048u * 2u)

/* ---- part 2: VF3's probe ---- */

/* the vertex, draw and viewport records as r3d_gpu.h's GV and r3d.hlsl's Draw and Vp (raw buffers, read by offset) */
typedef struct { float clip[4], view[3], normal[3], misc[4], lodbase; Uint32 draw, quad; } GV;
typedef struct
{
    float colour[4];
    Uint32 flags;
    Sint32 format, tx, ty, tw, th, page, wrap;
    float levels, shininess, spec_value, fog_intensity;
    Uint32 vp;
    float flip;
    Sint32 flip_x, flip_y;
} GDraw;
typedef struct { float sun[4], light[4], spot_ellipse[4], spot_range[4], spot_colour[4], spot_fog_colour[4], fog[4], fog2[4]; } GVp;
SDL_COMPILE_TIME_ASSERT(gv, sizeof(GV) == 68);
SDL_COMPILE_TIME_ASSERT(gdraw, sizeof(GDraw) == 80);
SDL_COMPILE_TIME_ASSERT(gvp, sizeof(GVp) == 128);

enum { VS_POLY, FS_OPQ, FS_TR, FS_OPQ_Q, FS_TR_Q, VS_QUAD, FS_FOG, FS_OUT, NSHADERS };
static const struct { const char *name; SDL_GPUShaderStage stage; int samplers, storage, uniforms; } shader_info[NSHADERS] =
{
    { "vs_poly", SDL_GPU_SHADERSTAGE_VERTEX, 0, 0, 0 },
    { "fs_opq", SDL_GPU_SHADERSTAGE_FRAGMENT, 1, 3, 1 },
    { "fs_tr", SDL_GPU_SHADERSTAGE_FRAGMENT, 1, 3, 1 },
    { "fs_opq_q", SDL_GPU_SHADERSTAGE_FRAGMENT, 1, 4, 1 },
    { "fs_tr_q", SDL_GPU_SHADERSTAGE_FRAGMENT, 1, 4, 1 },
    { "vs_quad", SDL_GPU_SHADERSTAGE_VERTEX, 0, 0, 1 },
    { "fs_fog", SDL_GPU_SHADERSTAGE_FRAGMENT, 0, 0, 1 },
    { "fs_out", SDL_GPU_SHADERSTAGE_FRAGMENT, 3, 0, 1 },
};

static void *read_file( const char *path, size_t *size )
{
    FILE *f = fopen( path, "rb" );
    void *data = NULL;
    long n;
    if (!f) return NULL;
    if (!fseek( f, 0, SEEK_END ) && (n = ftell( f )) > 0 && !fseek( f, 0, SEEK_SET ) && (data = malloc( n )))
    {
        if (fread( data, 1, n, f ) == (size_t)n) *size = n;
        else { free( data ); data = NULL; }
    }
    fclose( f );
    return data;
}

/* FNV-1a of a shader file, to tell which build's shaders were used */
static Uint32 fnv1a( const Uint8 *p, size_t n )
{
    Uint32 h = 2166136261u;
    while (n--) h = (h ^ *p++) * 16777619u;
    return h;
}

/* a pipeline as R3dGpu::init's pipeline() lambda */
static SDL_GPUGraphicsPipeline *vf3_pipeline( SDL_GPUDevice *dev, SDL_GPUShader *vs, SDL_GPUShader *fs, const SDL_GPUTextureFormat *targets,
                                              unsigned ntargets, bool poly, bool depth, SDL_GPUCompareOp cmp, bool layered, bool strip,
                                              SDL_GPUTextureFormat ds_format )
{
    static const SDL_GPUVertexBufferDescription vb = { 0, sizeof(GV), SDL_GPU_VERTEXINPUTRATE_VERTEX, 0 };
    static const SDL_GPUVertexAttribute va[7] =
    {
        { 0, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, offsetof(GV, clip) },
        { 1, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, offsetof(GV, view) },
        { 2, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT3, offsetof(GV, normal) },
        { 3, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT4, offsetof(GV, misc) },
        { 4, 0, SDL_GPU_VERTEXELEMENTFORMAT_FLOAT, offsetof(GV, lodbase) },
        { 5, 0, SDL_GPU_VERTEXELEMENTFORMAT_UINT, offsetof(GV, draw) },
        { 6, 0, SDL_GPU_VERTEXELEMENTFORMAT_UINT, offsetof(GV, quad) },
    };
    SDL_GPUColorTargetDescription cts[4];
    SDL_GPUGraphicsPipelineCreateInfo ci;
    unsigned i;

    memset( &ci, 0, sizeof(ci) );
    memset( cts, 0, sizeof(cts) );
    ci.vertex_shader = vs;
    ci.fragment_shader = fs;
    if (poly)
    {
        ci.vertex_input_state.vertex_buffer_descriptions = &vb;
        ci.vertex_input_state.num_vertex_buffers = 1;
        ci.vertex_input_state.vertex_attributes = va;
        ci.vertex_input_state.num_vertex_attributes = 7;
    }
    ci.primitive_type = strip ? SDL_GPU_PRIMITIVETYPE_TRIANGLESTRIP : SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
    ci.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
    ci.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
    ci.rasterizer_state.front_face = SDL_GPU_FRONTFACE_COUNTER_CLOCKWISE;
    ci.rasterizer_state.enable_depth_clip = true;
    ci.multisample_state.sample_count = SDL_GPU_SAMPLECOUNT_1;
    if (depth)
    {
        ci.depth_stencil_state.enable_depth_test = true;
        ci.depth_stencil_state.enable_depth_write = true;
        ci.depth_stencil_state.compare_op = cmp;
        if (layered)
        {
            SDL_GPUStencilOpState s = { SDL_GPU_STENCILOP_KEEP, SDL_GPU_STENCILOP_INCREMENT_AND_CLAMP,
                                        SDL_GPU_STENCILOP_INCREMENT_AND_CLAMP, SDL_GPU_COMPAREOP_EQUAL };
            ci.depth_stencil_state.front_stencil_state = s;
            ci.depth_stencil_state.back_stencil_state = s;
            ci.depth_stencil_state.compare_mask = 0x7f;
            ci.depth_stencil_state.write_mask = 0x7f;
            ci.depth_stencil_state.enable_stencil_test = true;
        }
        ci.target_info.depth_stencil_format = ds_format;
        ci.target_info.has_depth_stencil_target = true;
    }
    for (i = 0; i < ntargets; i++) cts[i].format = targets[i];
    ci.target_info.color_target_descriptions = cts;
    ci.target_info.num_color_targets = ntargets;
    return p_SDL_CreateGPUGraphicsPipeline( dev, &ci );
}

static SDL_GPUColorTargetInfo colour_target( SDL_GPUTexture *t, bool clear )
{
    SDL_GPUColorTargetInfo c;
    memset( &c, 0, sizeof(c) );
    c.texture = t;
    c.load_op = clear ? SDL_GPU_LOADOP_CLEAR : SDL_GPU_LOADOP_LOAD;
    c.store_op = SDL_GPU_STOREOP_STORE;
    return c;
}

/* a texture downloaded (bpp bytes a pixel) into memory the caller frees */
static void *download( SDL_GPUDevice *dev, SDL_GPUTexture *tex, unsigned bpp, int *failed, const char *what )
{
    SDL_GPUTransferBufferCreateInfo ti = {0};
    SDL_GPUTransferBuffer *dl;
    SDL_GPUCommandBuffer *cmd;
    SDL_GPUCopyPass *cp;
    SDL_GPUFence *fence;
    SDL_GPUTextureRegion src = {0};
    SDL_GPUTextureTransferInfo dst = {0};
    void *copy = NULL;
    const void *m;
    char step[64];

    ti.usage = SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD;
    ti.size = W * H * bpp;
    snprintf( step, sizeof(step), "download %s", what );
    if (!(dl = p_SDL_CreateGPUTransferBuffer( dev, &ti )) || !(cmd = p_SDL_AcquireGPUCommandBuffer( dev )))
    {
        say( "  %-44s FAILED: %s\n", step, p_SDL_GetError() );
        ++*failed;
        if (dl) p_SDL_ReleaseGPUTransferBuffer( dev, dl );
        return NULL;
    }
    cp = p_SDL_BeginGPUCopyPass( cmd );
    src.texture = tex;
    src.w = W;
    src.h = H;
    src.d = 1;
    dst.transfer_buffer = dl;
    dst.pixels_per_row = W;
    dst.rows_per_layer = H;
    p_SDL_DownloadFromGPUTexture( cp, &src, &dst );
    p_SDL_EndGPUCopyPass( cp );
    fence = p_SDL_SubmitGPUCommandBufferAndAcquireFence( cmd );
    if (fence && p_SDL_WaitForGPUFences( dev, true, &fence, 1 ) && (m = p_SDL_MapGPUTransferBuffer( dev, dl, false )))
    {
        if ((copy = malloc( ti.size ))) memcpy( copy, m, ti.size );
        p_SDL_UnmapGPUTransferBuffer( dev, dl );
    }
    else
    {
        say( "  %-44s FAILED: %s\n", step, p_SDL_GetError() );
        ++*failed;
    }
    if (fence) p_SDL_ReleaseGPUFence( dev, fence );
    p_SDL_ReleaseGPUTransferBuffer( dev, dl );
    return copy;
}

/* the polygon: corners at +-0.9 of the target in clip space, w 10 (a polygon at z -10, as VF3's probe's), the depth
 * as r3d_gpu.cpp's (NEAR, so NEAR / w after the divide) */
#define POLY_EDGE 0.9f
static unsigned covered( int size )
{
    /* the pixels whose centres are inside, as the rasteriser's rule (no centre falls on these edges) */
    const double lo = size * (1 - POLY_EDGE) / 2, hi = size * (1 + POLY_EDGE) / 2;
    unsigned n = 0;
    int x;
    for (x = 0; x < size; x++) n += x + 0.5 >= lo && x + 0.5 < hi;
    return n;
}

static unsigned expected_inside( void )
{
    return covered( W ) * covered( H );
}

/* ---- part 3: VF3's textures, quads and layered polygons ----
 * 64x64 tiles drawn by VF3's opaque pipelines into the same targets, each compared, pixel by pixel, with the same
 * arithmetic done here on the CPU (r3d.hlsl's decode, tex_locations, fetch, bilinear and level choice): the twelve
 * texture formats; format 0 at far, odd and high-page texture RAM addresses and at mip level 1; the alpha test and
 * the texture's alpha (pixels discarded: the cleared layers' 0 there); a whole quad
 * (FS_QUADS: its corners from the quads buffer, its depth written); two layered polygons over each other (the stencil
 * keeps the first) and two plain ones (the second wins). The texture RAM is a fixed pseudo-random pattern. */
enum { TILE = 64, TILE_STEP = 72 };
enum { F_TEXTURED = 1, F_ALPHA_TEST = 2, F_TEX_ALPHA = 4 };
static const int MIP_X[12] = { 0, 1024, 1536, 1792, 1920, 1984, 2016, 2032, 2040, 2044, 2046, 2047 };
static const int MIP_Y[11] = { 0, 512, 768, 896, 960, 992, 1008, 1016, 1020, 1022, 1023 };
typedef struct { float corner[4][4], a[4][12]; } GQuad;
SDL_COMPILE_TIME_ASSERT(gquad, sizeof(GQuad) == 256);

typedef struct { float r, g, b, a; } F4;
static F4 f4( float r, float g, float b, float a ) { F4 c = { r, g, b, a }; return c; }
static F4 f4_lerp( F4 x, F4 y, float k )
{
    return f4( x.r + (y.r - x.r) * k, x.g + (y.g - x.g) * k, x.b + (y.b - x.b) * k, x.a + (y.a - x.a) * k );
}
static float fract_( float x ) { return x - floorf( x ); }

static F4 ref_decode( int type, unsigned v )
{
    float g;
    unsigned n, b;
    switch (type)
    {
    case 0: return f4( ((v >> 10) & 31) / 31.0f, ((v >> 5) & 31) / 31.0f, (v & 31) / 31.0f, 1.0f - (float)((v >> 15) & 1) );
    case 1: g = (v & 15) / 15.0f; return f4( g, g, g, ((v >> 4) & 15) / 15.0f );
    case 2: g = ((v >> 4) & 15) / 15.0f; return f4( g, g, g, (v & 15) / 15.0f );
    case 3: g = ((v >> 8) & 15) / 15.0f; return f4( g, g, g, ((v >> 12) & 15) / 15.0f );
    case 4: g = ((v >> 12) & 15) / 15.0f; return f4( g, g, g, ((v >> 8) & 15) / 15.0f );
    case 5: b = v & 0xff; g = b / 255.0f; return f4( g, g, g, b == 255 ? 0.0f : 1.0f );
    case 6: b = (v >> 8) & 0xff; g = b / 255.0f; return f4( g, g, g, b == 255 ? 0.0f : 1.0f );
    case 7: return f4( ((v >> 12) & 15) / 15.0f, ((v >> 8) & 15) / 15.0f, ((v >> 4) & 15) / 15.0f, (v & 15) / 15.0f );
    case 8: case 9: case 10: case 11:
        n = (v >> ((type - 8) * 4)) & 15; g = n / 15.0f; return f4( g, g, g, n == 15 ? 0.0f : 1.0f );
    }
    return f4( 0, 0, 0, 0 );
}

static float ref_tex_locations( int wrap, float size, float u, float *u0, float *u1 )
{
    const float texel = 1.0f / size, half_ = 0.5f / size;
    if (wrap == 0)
    {
        u = u * size - 0.5f;
        *u0 = fract_( (floorf( u ) + 0.5f) / size );
        *u1 = fract_( *u0 + texel );
        return fract_( u );
    }
    if (wrap == 1) u = fract_( u ) * size - 0.5f;
    else
    {
        float m = u - 2.0f * floorf( u / 2.0f );
        u = floorf( m ) > 0 ? 1.0f - fract_( u ) : fract_( u );
        u = u * size - 0.5f;
    }
    *u0 = (floorf( u ) + 0.5f) / size;
    *u1 = *u0 + texel;
    if (*u0 < 0) *u0 = 0;
    if (*u1 >= 1) *u1 = 1 - half_;
    return fract_( u );
}

static F4 ref_fetch( const Uint16 *texram, const GDraw *d, int page, int level, int x, int y )
{
    unsigned at;
    x &= (int)(2047u >> level);
    y &= (int)(1023u >> level);
    at = (unsigned)(page * 1024 + MIP_Y[level] + y) * 2048u + (unsigned)(MIP_X[level] + x);
    return ref_decode( d->format, texram[at] );
}

static F4 ref_bilinear( const Uint16 *texram, const GDraw *d, int level, float u, float v )
{
    const float sw = (float)(d->tw >> level), sh = (float)(d->th >> level);
    const int px = d->tx >> level, py = d->ty >> level;
    float u0, u1, v0, v1, a, b;
    int x0, x1, y0, y1;
    a = ref_tex_locations( d->wrap & 3, sw, u, &u0, &u1 );
    b = ref_tex_locations( (d->wrap >> 2) & 3, sh, v, &v0, &v1 );
    x0 = (int)(u0 * sw + px); x1 = (int)(u1 * sw + px); y0 = (int)(v0 * sh + py); y1 = (int)(v1 * sh + py);
    {
        F4 p00 = ref_fetch( texram, d, d->page, level, x0, y0 ), p10 = ref_fetch( texram, d, d->page, level, x1, y0 );
        F4 p01 = ref_fetch( texram, d, d->page, level, x0, y1 ), p11 = ref_fetch( texram, d, d->page, level, x1, y1 );
#define RGB_FROM(dst, src) ((dst).r = (src).r, (dst).g = (src).g, (dst).b = (src).b)
        if (d->flags & F_ALPHA_TEST)
        {
            if (p00.a > p10.a) RGB_FROM( p10, p00 );
            if (p00.a > p01.a) RGB_FROM( p01, p00 );
            if (p10.a > p00.a) RGB_FROM( p00, p10 );
            if (p10.a > p11.a) RGB_FROM( p11, p10 );
            if (p01.a > p00.a) RGB_FROM( p00, p01 );
            if (p01.a > p11.a) RGB_FROM( p11, p01 );
            if (p11.a > p01.a) RGB_FROM( p01, p11 );
            if (p11.a > p10.a) RGB_FROM( p10, p11 );
        }
#undef RGB_FROM
        return f4_lerp( f4_lerp( p00, p10, a ), f4_lerp( p01, p11, a ), b );
    }
}

/* FS_POLY's opaque-layer colour for an unlit, fogless polygon at w 1; a = -1 when it discards the pixel */
static F4 ref_pixel( const Uint16 *texram, const GDraw *d, float lodbase, float u, float v )
{
    F4 t = f4( 1, 1, 1, 1 ), c;
    if (d->flags & F_TEXTURED)
    {
        float lod = -log2f( lodbase ), fl = lod < 0 ? 0 : lod > d->levels ? d->levels : lod, fr;
        int il = (int)fl;
        t = ref_bilinear( texram, d, il, u, v );
        fr = fl - il;
        if (fr > 0) t = f4_lerp( t, ref_bilinear( texram, d, il + 1, u, v ), fr );
        if ((d->flags & F_ALPHA_TEST) && t.a < 32.0f / 255.0f) return f4( 0, 0, 0, -1 );
        if (d->flags & F_TEX_ALPHA) { if (t.a < 1.0f) return f4( 0, 0, 0, -1 ); }
        else if (!(d->flags & F_ALPHA_TEST)) t.a = 1;
    }
    c = f4( t.r * d->colour[0], t.g * d->colour[1], t.b * d->colour[2], t.a * d->colour[3] );
    if (c.a < 1.0f / 32.0f) return f4( 0, 0, 0, -1 );
    c.r = SDL_min( c.r, 1.0f ); c.g = SDL_min( c.g, 1.0f ); c.b = SDL_min( c.b, 1.0f );
    return c;
}

struct tile
{
    const char *name;
    int quad;          /* drawn as a whole quad (FS_QUADS) */
    int layered;       /* layered: the stencil keeps the first polygon */
    int pair;          /* a second polygon over it, in colour2 */
    int format, tx, ty, page, levels;
    float lodbase;
    float colour[4], colour2[4];
    Uint32 flags;      /* more of r3d.hlsl's F_ flags */
};

static const struct tile tiles[] =
{
    { "format 0 (ARGB1555)", 0, 0, 0, 0, 0, 0, 0, 0, 1, {1,1,1,1}, {0,0,0,0}, 0 },
    { "format 1 (A4L4 low)", 0, 0, 0, 1, 0, 0, 0, 0, 1, {1,1,1,1}, {0,0,0,0}, 0 },
    { "format 2 (L4A4 low)", 0, 0, 0, 2, 0, 0, 0, 0, 1, {1,1,1,1}, {0,0,0,0}, 0 },
    { "format 3 (A4L4 high)", 0, 0, 0, 3, 0, 0, 0, 0, 1, {1,1,1,1}, {0,0,0,0}, 0 },
    { "format 4 (L4A4 high)", 0, 0, 0, 4, 0, 0, 0, 0, 1, {1,1,1,1}, {0,0,0,0}, 0 },
    { "format 5 (L8 low)", 0, 0, 0, 5, 0, 0, 0, 0, 1, {1,1,1,1}, {0,0,0,0}, 0 },
    { "format 6 (L8 high)", 0, 0, 0, 6, 0, 0, 0, 0, 1, {1,1,1,1}, {0,0,0,0}, 0 },
    { "format 7 (RGBA4444)", 0, 0, 0, 7, 0, 0, 0, 0, 1, {1,1,1,1}, {0,0,0,0}, 0 },
    { "format 8 (L4 nibble 0)", 0, 0, 0, 8, 0, 0, 0, 0, 1, {1,1,1,1}, {0,0,0,0}, 0 },
    { "format 9 (L4 nibble 1)", 0, 0, 0, 9, 0, 0, 0, 0, 1, {1,1,1,1}, {0,0,0,0}, 0 },
    { "format 10 (L4 nibble 2)", 0, 0, 0, 10, 0, 0, 0, 0, 1, {1,1,1,1}, {0,0,0,0}, 0 },
    { "format 11 (L4 nibble 3)", 0, 0, 0, 11, 0, 0, 0, 0, 1, {1,1,1,1}, {0,0,0,0}, 0 },
    { "odd texel x1 y1", 0, 0, 0, 0, 1, 1, 0, 0, 1, {1,1,1,1}, {0,0,0,0}, 0 },
    { "x1024 y512 page 0", 0, 0, 0, 0, 1024, 512, 0, 0, 1, {1,1,1,1}, {0,0,0,0}, 0 },
    { "page 1 (the upper 4 MiB)", 0, 0, 0, 0, 0, 0, 1, 0, 1, {1,1,1,1}, {0,0,0,0}, 0 },
    { "x1984 y960 page 1 (the end)", 0, 0, 0, 0, 1984, 960, 1, 0, 1, {1,1,1,1}, {0,0,0,0}, 0 },
    { "x999 y700 page 1", 0, 0, 0, 0, 999, 700, 1, 0, 1, {1,1,1,1}, {0,0,0,0}, 0 },
    { "mip level 1, page 0", 0, 0, 0, 0, 0, 0, 0, 1, 0.5f, {1,1,1,1}, {0,0,0,0}, 0 },
    { "mip level 1, page 1", 0, 0, 0, 7, 512, 256, 1, 1, 0.5f, {1,1,1,1}, {0,0,0,0}, 0 },
    { "colour times texture", 0, 0, 0, 0, 64, 64, 0, 0, 1, {0.5f,0.25f,1,1}, {0,0,0,0}, 0 },
    { "a whole quad (FS_QUADS)", 1, 0, 0, 0, 512, 256, 1, 0, 1, {1,1,1,1}, {0,0,0,0}, 0 },
    { "a whole quad, format 7", 1, 0, 0, 7, 128, 64, 0, 0, 1, {1,1,1,1}, {0,0,0,0}, 0 },
    { "alpha test, format 0", 0, 0, 0, 0, 256, 128, 0, 0, 1, {1,1,1,1}, {0,0,0,0}, F_ALPHA_TEST },
    { "alpha test, format 7", 0, 0, 0, 7, 700, 300, 1, 0, 1, {1,1,1,1}, {0,0,0,0}, F_ALPHA_TEST },
    { "texture alpha, format 7", 0, 0, 0, 7, 300, 600, 0, 0, 1, {1,1,1,1}, {0,0,0,0}, F_TEX_ALPHA },
    { "alpha test + texture alpha, 8", 0, 0, 0, 8, 1200, 900, 1, 0, 1, {1,1,1,1}, {0,0,0,0}, F_ALPHA_TEST | F_TEX_ALPHA },
    { "layered pair (first kept)", 0, 1, 1, -1, 0, 0, 0, 0, 1, {1,0,0,1}, {0,1,0,1}, 0 },
    { "plain pair (second wins)", 0, 0, 1, -1, 0, 0, 0, 0, 1, {1,0,0,1}, {0,1,0,1}, 0 },
};
#define NTILES (sizeof(tiles) / sizeof(tiles[0]))

static void tile_origin( unsigned i, int *x0, int *y0 )
{
    const unsigned per_row = (W - 8) / TILE_STEP;
    *x0 = 8 + (int)(i % per_row) * TILE_STEP;
    *y0 = 8 + (int)(i / per_row) * TILE_STEP;
}

/* six vertices of a 64x64 tile at w 1: u, v 0..1 over it */
static void tile_verts( GV *v, int x0, int y0, Uint32 draw, Uint32 quad, float lodbase )
{
    static const int corner[6][2] = { { 0, 0 }, { 1, 0 }, { 1, 1 }, { 0, 0 }, { 1, 1 }, { 0, 1 } };
    unsigned k;
    for (k = 0; k < 6; k++)
    {
        const float x = (float)(x0 + corner[k][0] * TILE), y = (float)(y0 + corner[k][1] * TILE);
        memset( &v[k], 0, sizeof(v[k]) );
        v[k].clip[0] = x / W * 2 - 1;
        v[k].clip[1] = 1 - y / H * 2;
        v[k].clip[2] = 1e-3f;
        v[k].clip[3] = 1;
        v[k].view[2] = -1;
        v[k].normal[2] = 1;
        v[k].misc[0] = (float)corner[k][0];
        v[k].misc[1] = (float)corner[k][1];
        v[k].lodbase = lodbase;
        v[k].draw = draw;
        v[k].quad = quad;
    }
}

static int vf3_textures( SDL_GPUDevice *dev, SDL_GPUTexture **tex, SDL_GPUBuffer **buf, SDL_GPUGraphicsPipeline *p_opq,
                         SDL_GPUGraphicsPipeline *p_opq_q, SDL_GPUGraphicsPipeline *p_opq_l, SDL_GPUGraphicsPipeline *p_out,
                         SDL_GPUSampler *sampler )
{
    GV verts[NTILES * 2 * 6];
    GDraw draws[NTILES * 2];
    GQuad quads[NTILES];
    GVp vp;
    Uint16 *texram;
    Uint32 *outpx = NULL, nverts = 0, ndraws = 0, nquads = 0, first[NTILES][2], seed = 12345;
    SDL_GPUBuffer *qbuf = NULL;
    SDL_GPUTransferBuffer *tb = NULL;
    int failed = 0, wrong_tiles = 0;
    unsigned i, k;

    say( "  VF3's textures, quads and layers (%u tiles of %ux%u, compared with the CPU's arithmetic)\n", (unsigned)NTILES, TILE, TILE );
    if (!(texram = malloc( TEXRAM_SIZE ))) return 1;
    for (i = 0; i < TEXRAM_SIZE / 2; i++)
    {
        seed = seed * 1664525u + 1013904223u;
        texram[i] = (Uint16)(seed >> 16);
    }
    memset( draws, 0, sizeof(draws) );
    memset( quads, 0, sizeof(quads) );
    memset( &vp, 0, sizeof(vp) );
    vp.light[1] = 1.0f;
    vp.spot_ellipse[2] = vp.spot_ellipse[3] = 1.0f;
    for (i = 0; i < NTILES; i++)
    {
        const struct tile *t = &tiles[i];
        int x0, y0, n;
        tile_origin( i, &x0, &y0 );
        for (n = 0; n < (t->pair ? 2 : 1); n++)
        {
            GDraw *d = &draws[ndraws];
            memcpy( d->colour, n ? t->colour2 : t->colour, sizeof(d->colour) );
            d->flags = (t->format >= 0 ? F_TEXTURED : 0) | t->flags;
            d->format = t->format < 0 ? 0 : t->format;
            d->tx = t->tx; d->ty = t->ty; d->tw = TILE; d->th = TILE; d->page = t->page;
            d->levels = (float)t->levels;
            first[i][n] = nverts;
            if (t->quad)
            {
                GQuad *q = &quads[nquads];
                static const int c[4][2] = { { 0, 0 }, { 1, 0 }, { 1, 1 }, { 0, 1 } };
                for (k = 0; k < 4; k++)
                {
                    q->corner[k][0] = (float)(x0 + c[k][0] * TILE);
                    q->corner[k][1] = (float)(y0 + c[k][1] * TILE);
                    q->corner[k][2] = 1.0f;          /* 1/w */
                    q->a[k][2] = -1;                  /* view z */
                    q->a[k][5] = 1;                   /* normal z */
                    q->a[k][6] = (float)c[k][0];      /* u */
                    q->a[k][7] = (float)c[k][1];      /* v */
                    q->a[k][10] = t->lodbase;
                }
                q->corner[0][3] = 1.0f;  /* convex */
                tile_verts( &verts[nverts], x0, y0, ndraws, nquads++, t->lodbase );
            }
            else tile_verts( &verts[nverts], x0, y0, ndraws, 0xffffffffu, t->lodbase );
            nverts += 6;
            ndraws++;
        }
    }
    {
        SDL_GPUBufferCreateInfo bi = {0};
        bi.usage = SDL_GPU_BUFFERUSAGE_GRAPHICS_STORAGE_READ;
        bi.size = 65536;
        STEP( (qbuf = p_SDL_CreateGPUBuffer( dev, &bi )) != NULL, "buffer quads (storage)" );
        if (!qbuf) goto done;
    }
    {
        const Uint32 vbytes = nverts * sizeof(GV), dbytes = ndraws * sizeof(GDraw), pbytes = sizeof(vp),
                     qbytes = nquads * sizeof(GQuad);
        const Uint32 from[5] = { 0, vbytes, vbytes + dbytes, vbytes + dbytes + pbytes, vbytes + dbytes + pbytes + qbytes };
        const Uint32 size[5] = { vbytes, dbytes, pbytes, qbytes, TEXRAM_SIZE };
        SDL_GPUBuffer *const dst_buf[5] = { buf[VBUF], buf[DBUF], buf[PBUF], qbuf, buf[TEXRAM] };
        SDL_GPUTransferBufferCreateInfo ti = {0};
        SDL_GPUCommandBuffer *cmd;
        SDL_GPUCopyPass *cp;
        SDL_GPURenderPass *rp;
        SDL_GPUColorTargetInfo c[4];
        SDL_GPUDepthStencilTargetInfo dt;
        SDL_GPUViewport gvp = { 0, 0, W, H, 0, 1 };
        SDL_Rect sc = { 0, 0, W, H };
        const float frame_u[4] = { 0, 2, 2, 0 }, rect[4] = { -1, -1, 1, 1 };
        const Sint32 ss[4] = { 1, 0, 0, 0 };
        Uint8 *map;

        ti.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
        ti.size = from[4] + TEXRAM_SIZE;
        STEP( (tb = p_SDL_CreateGPUTransferBuffer( dev, &ti )) != NULL, "upload transfer buffer (tiles)" );
        if (!tb) goto done;
        if (!(map = p_SDL_MapGPUTransferBuffer( dev, tb, true ))) { STEP( 0, "map it (cycle)" ); goto done; }
        memcpy( map, verts, vbytes );
        memcpy( map + from[1], draws, dbytes );
        memcpy( map + from[2], &vp, pbytes );
        memcpy( map + from[3], quads, qbytes );
        memcpy( map + from[4], texram, TEXRAM_SIZE );
        p_SDL_UnmapGPUTransferBuffer( dev, tb );
        if (!(cmd = p_SDL_AcquireGPUCommandBuffer( dev ))) { STEP( 0, "command buffer (tiles)" ); goto done; }
        cp = p_SDL_BeginGPUCopyPass( cmd );
        for (i = 0; i < 5; i++)
        {
            SDL_GPUTransferBufferLocation src = { tb, from[i] };
            SDL_GPUBufferRegion dst = { dst_buf[i], 0, size[i] };
            if (size[i]) p_SDL_UploadToGPUBuffer( cp, &src, &dst, false );
        }
        p_SDL_EndGPUCopyPass( cp );
        c[0] = colour_target( tex[TX_BASE], true );
        c[1] = colour_target( tex[TX_T1], true );
        c[2] = colour_target( tex[TX_T2], true );
        c[3] = colour_target( tex[TX_ODEPTH], true );
        memset( &dt, 0, sizeof(dt) );
        dt.texture = tex[TX_DS];
        dt.load_op = SDL_GPU_LOADOP_CLEAR;
        dt.store_op = SDL_GPU_STOREOP_DONT_CARE;
        dt.stencil_load_op = SDL_GPU_LOADOP_CLEAR;
        dt.stencil_store_op = SDL_GPU_STOREOP_DONT_CARE;
        rp = p_SDL_BeginGPURenderPass( cmd, c, 4, &dt );
        {
            SDL_GPUBufferBinding vb = { buf[VBUF], 0 };
            SDL_GPUTextureSamplerBinding sb = { tex[TX_OUT], sampler };
            SDL_GPUBuffer *storage[4] = { buf[TEXRAM], buf[DBUF], buf[PBUF], qbuf };
            p_SDL_BindGPUVertexBuffers( rp, 0, &vb, 1 );
            for (i = 0; i < NTILES; i++)
            {
                const struct tile *t = &tiles[i];
                int n;
                p_SDL_BindGPUGraphicsPipeline( rp, t->quad ? p_opq_q : t->layered ? p_opq_l : p_opq );
                p_SDL_BindGPUFragmentSamplers( rp, 0, &sb, 1 );
                p_SDL_BindGPUFragmentStorageBuffers( rp, 0, storage, t->quad ? 4 : 3 );
                p_SDL_PushGPUFragmentUniformData( cmd, 0, frame_u, sizeof(frame_u) );
                p_SDL_SetGPUStencilReference( rp, 0 );
                p_SDL_SetGPUViewport( rp, &gvp );
                p_SDL_SetGPUScissor( rp, &sc );
                for (n = 0; n < (t->pair ? 2 : 1); n++) p_SDL_DrawGPUPrimitives( rp, 6, 1, first[i][n], 0 );
            }
        }
        p_SDL_EndGPURenderPass( rp );
        c[0] = colour_target( tex[TX_OUT], true );
        rp = p_SDL_BeginGPURenderPass( cmd, c, 1, NULL );
        {
            SDL_GPUTextureSamplerBinding sb[3] = { { tex[TX_BASE], sampler }, { tex[TX_T1], sampler }, { tex[TX_T2], sampler } };
            p_SDL_BindGPUGraphicsPipeline( rp, p_out );
            p_SDL_BindGPUFragmentSamplers( rp, 0, sb, 3 );
            p_SDL_SetGPUViewport( rp, &gvp );
            p_SDL_PushGPUVertexUniformData( cmd, 0, rect, sizeof(rect) );
            p_SDL_PushGPUFragmentUniformData( cmd, 0, ss, sizeof(ss) );
            p_SDL_DrawGPUPrimitives( rp, 4, 1, 0, 0 );
        }
        p_SDL_EndGPURenderPass( rp );
        STEP( p_SDL_SubmitGPUCommandBuffer( cmd ), "submit (tiles)" );
    }
    if (!(outpx = download( dev, tex[TX_OUT], 4, &failed, "output (tiles)" ))) goto done;
    for (i = 0, ndraws = 0; i < NTILES; i++)
    {
        const struct tile *t = &tiles[i];
        const GDraw *d = &draws[t->pair && !t->layered ? ndraws + 1 : ndraws];
        unsigned wrong = 0, maxdiff = 0, first_x = 0, first_y = 0, got = 0, want = 0;
        int x0, y0, x, y;
        tile_origin( i, &x0, &y0 );
        for (y = 0; y < TILE; y++)
            for (x = 0; x < TILE; x++)
            {
                /* the pixel's u, v and a hair either side: where the GPU's rounding can put a texel's edge or an
                 * alpha threshold either way, any of those answers is right */
                static const float hair[5][2] = { { 0, 0 }, { 1e-4f, 0 }, { -1e-4f, 0 }, { 0, 1e-4f }, { 0, -1e-4f } };
                const Uint32 px = outpx[(y0 + y) * W + x0 + x];
                unsigned diff = ~0u, best = 0, h;
                for (h = 0; h < 5; h++)
                {
                    const F4 c = ref_pixel( texram, d, t->lodbase, (x + 0.5f) / TILE + hair[h][0], (y + 0.5f) / TILE + hair[h][1] );
                    const int e[4] = { (int)lroundf( c.r * 255 ), (int)lroundf( c.g * 255 ), (int)lroundf( c.b * 255 ), c.a < 0 ? 0 : 255 };
                    unsigned dmax = 0, ch;
                    for (ch = 0; ch < 4; ch++)
                    {
                        const int g = (px >> (8 * ch)) & 0xff, dd = g > e[ch] ? g - e[ch] : e[ch] - g;
                        if ((unsigned)dd > dmax) dmax = dd;
                    }
                    if (!h) best = (Uint32)e[0] | (Uint32)e[1] << 8 | (Uint32)e[2] << 16 | (Uint32)e[3] << 24;
                    if (dmax < diff) diff = dmax;
                }
                if (diff > maxdiff) maxdiff = diff;
                if (diff > 3 && !wrong++)
                {
                    first_x = x; first_y = y; got = px; want = best;
                }
            }
        say( "  tile %-30s %s", t->name, wrong ? "WRONG" : "ok" );
        if (wrong) say( ": %u of %u pixels (by %u at most), first at %u,%u: %08x, want %08x\n", wrong, TILE * TILE, maxdiff,
                        first_x, first_y, got, want );
        else say( " (by %u at most)\n", maxdiff );
        if (wrong) wrong_tiles++;
        ndraws += t->pair ? 2 : 1;
    }
    say( "  VF3's textures: %d of %u tiles wrong\n", wrong_tiles, (unsigned)NTILES );
    failed += wrong_tiles;
done:
    free( outpx );
    free( texram );
    if (tb) p_SDL_ReleaseGPUTransferBuffer( dev, tb );
    if (qbuf) p_SDL_ReleaseGPUBuffer( dev, qbuf );
    return failed;
}

static int vf3_probe( SDL_GPUDevice *dev, const char *shader_folder, SDL_GPUTextureFormat ds_format, SDL_GPUTexture **tex,
                      SDL_GPUBuffer **buf )
{
    static const float corner[6][2] = { { -1, -1 }, { 1, -1 }, { 1, 1 }, { -1, -1 }, { 1, 1 }, { -1, 1 } };
    const SDL_GPUShaderFormat have = p_SDL_GetGPUShaderFormats( dev );
    const SDL_GPUShaderFormat fmt = (have & SDL_GPU_SHADERFORMAT_SPIRV) ? SDL_GPU_SHADERFORMAT_SPIRV : SDL_GPU_SHADERFORMAT_DXIL;
    const char *ext = fmt == SDL_GPU_SHADERFORMAT_SPIRV ? "spv" : "dxil";
    const SDL_GPUTextureFormat F16 = SDL_GPU_TEXTUREFORMAT_R16G16B16A16_FLOAT, F32 = SDL_GPU_TEXTUREFORMAT_R32_FLOAT;
    const SDL_GPUTextureFormat opq_targets[4] = { F16, F16, F16, F32 }, tr_targets[1] = { F16 }, fog_targets[3] = { F16, F16, F16 };
    const SDL_GPUTextureFormat out_targets[1] = { SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM };
    enum { P_OPQ, P_OPQ_L, P_TR, P_TR_L, P_OPQ_Q, P_OPQ_LQ, P_TR_Q, P_TR_LQ, P_FOG, P_OUT, NPIPES };
    static const char *const pipe_names[NPIPES] = { "opq", "opq layered", "tr", "tr layered", "opq quads", "opq layered quads",
                                                    "tr quads", "tr layered quads", "fog", "out" };
    SDL_GPUShader *sh[NSHADERS] = {0};
    SDL_GPUGraphicsPipeline *pipe[NPIPES] = {0};
    SDL_GPUSampler *sampler = NULL;
    SDL_GPUTransferBuffer *tb = NULL;
    Uint32 *outpx = NULL;
    Uint16 *basepx = NULL;
    float *depthpx = NULL;
    int failed = 0, missing = 0;
    unsigned i;
    char what[96], path[MAX_PATH + 64];

    say( "  VF3's probe (its shaders: %s" SEP "*.%s)\n", shader_folder, ext );
    for (i = 0; i < NSHADERS; i++)
    {
        SDL_GPUShaderCreateInfo ci;
        size_t size = 0;
        void *code;
        snprintf( path, sizeof(path), "%s" SEP "%s.%s", shader_folder, shader_info[i].name, ext );
        if (!(code = read_file( path, &size )))
        {
            say( "  shader %-37s MISSING (%s)\n", shader_info[i].name, path );
            missing++;
            continue;
        }
        memset( &ci, 0, sizeof(ci) );
        ci.format = fmt;
        ci.code = code;
        ci.code_size = size;
        ci.entrypoint = "main";
        ci.stage = shader_info[i].stage;
        ci.num_samplers = shader_info[i].samplers;
        ci.num_storage_buffers = shader_info[i].storage;
        ci.num_uniform_buffers = shader_info[i].uniforms;
        snprintf( what, sizeof(what), "shader %s (%u bytes, fnv %08x)", shader_info[i].name, (unsigned)size, fnv1a( code, size ) );
        STEP( (sh[i] = p_SDL_CreateGPUShader( dev, &ci )) != NULL, what );
        free( code );
    }
    if (missing)
    {
        say( "  VF3's probe: skipped, %d shader files missing\n", missing );
        return 0;
    }
    if (failed) goto done;
    pipe[P_OPQ] = vf3_pipeline( dev, sh[VS_POLY], sh[FS_OPQ], opq_targets, 4, true, true, SDL_GPU_COMPAREOP_GREATER_OR_EQUAL, false, false, ds_format );
    pipe[P_OPQ_L] = vf3_pipeline( dev, sh[VS_POLY], sh[FS_OPQ], opq_targets, 4, true, true, SDL_GPU_COMPAREOP_GREATER_OR_EQUAL, true, false, ds_format );
    pipe[P_TR] = vf3_pipeline( dev, sh[VS_POLY], sh[FS_TR], tr_targets, 1, true, true, SDL_GPU_COMPAREOP_GREATER, false, false, ds_format );
    pipe[P_TR_L] = vf3_pipeline( dev, sh[VS_POLY], sh[FS_TR], tr_targets, 1, true, true, SDL_GPU_COMPAREOP_GREATER, true, false, ds_format );
    pipe[P_OPQ_Q] = vf3_pipeline( dev, sh[VS_POLY], sh[FS_OPQ_Q], opq_targets, 4, true, true, SDL_GPU_COMPAREOP_GREATER_OR_EQUAL, false, false, ds_format );
    pipe[P_OPQ_LQ] = vf3_pipeline( dev, sh[VS_POLY], sh[FS_OPQ_Q], opq_targets, 4, true, true, SDL_GPU_COMPAREOP_GREATER_OR_EQUAL, true, false, ds_format );
    pipe[P_TR_Q] = vf3_pipeline( dev, sh[VS_POLY], sh[FS_TR_Q], tr_targets, 1, true, true, SDL_GPU_COMPAREOP_GREATER, false, false, ds_format );
    pipe[P_TR_LQ] = vf3_pipeline( dev, sh[VS_POLY], sh[FS_TR_Q], tr_targets, 1, true, true, SDL_GPU_COMPAREOP_GREATER, true, false, ds_format );
    pipe[P_FOG] = vf3_pipeline( dev, sh[VS_QUAD], sh[FS_FOG], fog_targets, 3, false, false, SDL_GPU_COMPAREOP_ALWAYS, false, true, ds_format );
    pipe[P_OUT] = vf3_pipeline( dev, sh[VS_QUAD], sh[FS_OUT], out_targets, 1, false, false, SDL_GPU_COMPAREOP_ALWAYS, false, true, ds_format );
    for (i = 0; i < NPIPES; i++)
    {
        snprintf( what, sizeof(what), "pipeline %s", pipe_names[i] );
        if (!pipe[i]) STEP( 0, what );
    }
    say( "  %-44s %s\n", "the ten pipelines", failed ? "not all made" : "ok" );
    {
        SDL_GPUSamplerCreateInfo si = {0};
        si.min_filter = si.mag_filter = SDL_GPU_FILTER_NEAREST;
        si.mipmap_mode = SDL_GPU_SAMPLERMIPMAPMODE_NEAREST;
        si.address_mode_u = si.address_mode_v = si.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
        STEP( (sampler = p_SDL_CreateGPUSampler( dev, &si )) != NULL, "sampler" );
    }
    if (failed) goto done;

    /* the uploads: vertices, one draw, one viewport, then the whole texture RAM (zeros: the polygon is untextured) */
    {
        GV verts[6];
        GDraw d;
        GVp v;
        const Uint32 vbytes = sizeof(verts), dbytes = sizeof(d), pbytes = sizeof(v);
        const Uint32 total = vbytes + dbytes + pbytes + TEXRAM_SIZE;
        SDL_GPUTransferBufferCreateInfo ti = {0};
        Uint8 *map;

        memset( verts, 0, sizeof(verts) );
        for (i = 0; i < 6; i++)
        {
            const float wv = 10.0f;
            verts[i].clip[0] = corner[i][0] * POLY_EDGE * wv;
            verts[i].clip[1] = corner[i][1] * POLY_EDGE * wv;
            verts[i].clip[2] = 1e-3f;  /* r3d_gpu.cpp's NEAR */
            verts[i].clip[3] = wv;
            verts[i].view[0] = corner[i][0] * 20;
            verts[i].view[1] = corner[i][1] * 20;
            verts[i].view[2] = -10;
            verts[i].normal[2] = 1;
            verts[i].lodbase = 1;
            verts[i].draw = 0;
            verts[i].quad = 0xffffffffu;
        }
        memset( &d, 0, sizeof(d) );
        d.colour[0] = d.colour[1] = d.colour[2] = d.colour[3] = 1.0f;  /* white, opaque, no flags: untextured, unlit */
        memset( &v, 0, sizeof(v) );
        v.light[1] = 1.0f;
        v.spot_ellipse[2] = v.spot_ellipse[3] = 1.0f;

        ti.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
        ti.size = total + total / 2;
        STEP( (tb = p_SDL_CreateGPUTransferBuffer( dev, &ti )) != NULL, "upload transfer buffer (VF3's size)" );
        if (!tb) goto done;
        map = p_SDL_MapGPUTransferBuffer( dev, tb, true );
        STEP( map != NULL, "map it (cycle)" );
        if (!map) goto done;
        memcpy( map, verts, vbytes );
        memcpy( map + vbytes, &d, dbytes );
        memcpy( map + vbytes + dbytes, &v, pbytes );
        memset( map + vbytes + dbytes + pbytes, 0, TEXRAM_SIZE );
        p_SDL_UnmapGPUTransferBuffer( dev, tb );
        {
            SDL_GPUCommandBuffer *cmd = p_SDL_AcquireGPUCommandBuffer( dev );
            const float frame_u[4] = { 0, 2, 2, 0 };  /* gx, xscale, yscale: the 2x picture */
            const float rect[4] = { -1, -1, 1, 1 };
            const Sint32 ss[4] = { 1, 0, 0, 0 };
            SDL_GPUCopyPass *cp;
            SDL_GPURenderPass *rp;
            SDL_GPUColorTargetInfo c[4];
            SDL_GPUDepthStencilTargetInfo dt;
            SDL_GPUViewport gvp = { 0, 0, W, H, 0, 1 };
            SDL_Rect sc = { 0, 0, W, H };
            STEP( cmd != NULL, "command buffer (render)" );
            if (!cmd) goto done;
            cp = p_SDL_BeginGPUCopyPass( cmd );
            {
                const Uint32 from[4] = { 0, vbytes, vbytes + dbytes, vbytes + dbytes + pbytes };
                const Uint32 size[4] = { vbytes, dbytes, pbytes, TEXRAM_SIZE };
                for (i = 0; i < NBUF; i++)
                {
                    SDL_GPUTransferBufferLocation src = { tb, from[i] };
                    SDL_GPUBufferRegion dst = { buf[i], 0, size[i] };
                    p_SDL_UploadToGPUBuffer( cp, &src, &dst, false );
                }
            }
            p_SDL_EndGPUCopyPass( cp );

            /* the fog layers: the three layers cleared (no fog in the probe's scene) */
            c[0] = colour_target( tex[TX_BASE], true );
            c[1] = colour_target( tex[TX_T1], true );
            c[2] = colour_target( tex[TX_T2], true );
            rp = p_SDL_BeginGPURenderPass( cmd, c, 3, NULL );
            STEP( rp != NULL, "fog pass (three layers cleared)" );
            if (!rp) goto done;
            p_SDL_EndGPURenderPass( rp );

            /* the opaque layer */
            c[0] = colour_target( tex[TX_BASE], false );
            c[1] = colour_target( tex[TX_T1], false );
            c[2] = colour_target( tex[TX_T2], false );
            c[3] = colour_target( tex[TX_ODEPTH], true );
            memset( &dt, 0, sizeof(dt) );
            dt.texture = tex[TX_DS];
            dt.clear_depth = 0.0f;
            dt.load_op = SDL_GPU_LOADOP_CLEAR;
            dt.store_op = SDL_GPU_STOREOP_DONT_CARE;
            dt.stencil_load_op = SDL_GPU_LOADOP_CLEAR;
            dt.stencil_store_op = SDL_GPU_STOREOP_DONT_CARE;
            rp = p_SDL_BeginGPURenderPass( cmd, c, 4, &dt );
            STEP( rp != NULL, "opaque pass (4 targets + depth)" );
            if (!rp) goto done;
            {
                SDL_GPUBufferBinding vb = { buf[VBUF], 0 };
                SDL_GPUTextureSamplerBinding sb = { tex[TX_OUT], sampler };
                SDL_GPUBuffer *storage[3] = { buf[TEXRAM], buf[DBUF], buf[PBUF] };
                p_SDL_BindGPUVertexBuffers( rp, 0, &vb, 1 );
                p_SDL_BindGPUGraphicsPipeline( rp, pipe[P_OPQ] );
                p_SDL_BindGPUFragmentSamplers( rp, 0, &sb, 1 );
                p_SDL_BindGPUFragmentStorageBuffers( rp, 0, storage, 3 );
                p_SDL_PushGPUFragmentUniformData( cmd, 0, frame_u, sizeof(frame_u) );
                p_SDL_SetGPUStencilReference( rp, 0 );
                p_SDL_SetGPUViewport( rp, &gvp );
                p_SDL_SetGPUScissor( rp, &sc );
                p_SDL_DrawGPUPrimitives( rp, 6, 1, 0, 0 );
            }
            p_SDL_EndGPURenderPass( rp );

            /* the three layers put together */
            c[0] = colour_target( tex[TX_OUT], true );
            rp = p_SDL_BeginGPURenderPass( cmd, c, 1, NULL );
            STEP( rp != NULL, "output pass (FS_OUT)" );
            if (!rp) goto done;
            {
                SDL_GPUTextureSamplerBinding sb[3] = { { tex[TX_BASE], sampler }, { tex[TX_T1], sampler }, { tex[TX_T2], sampler } };
                p_SDL_BindGPUGraphicsPipeline( rp, pipe[P_OUT] );
                p_SDL_BindGPUFragmentSamplers( rp, 0, sb, 3 );
                p_SDL_SetGPUViewport( rp, &gvp );
                p_SDL_PushGPUVertexUniformData( cmd, 0, rect, sizeof(rect) );
                p_SDL_PushGPUFragmentUniformData( cmd, 0, ss, sizeof(ss) );
                p_SDL_DrawGPUPrimitives( rp, 4, 1, 0, 0 );
            }
            p_SDL_EndGPURenderPass( rp );
            STEP( p_SDL_SubmitGPUCommandBuffer( cmd ), "submit (render)" );
        }
    }

    /* read_output(), then the opaque pass's own targets */
    outpx = download( dev, tex[TX_OUT], 4, &failed, "output (RGBA8)" );
    basepx = download( dev, tex[TX_BASE], 8, &failed, "base (RGBA16F)" );
    depthpx = download( dev, tex[TX_ODEPTH], 4, &failed, "odepth (R32F)" );
    {
        const unsigned n = W * H, centre = (H / 2) * W + W / 2, want = expected_inside();
        unsigned out_drawn = 0, out_white = 0, base_drawn = 0, depth_drawn = 0;
        for (i = 0; i < n; i++)
        {
            if (outpx) { out_drawn += (outpx[i] & 0xffffff) != 0; out_white += outpx[i] == 0xffffffffu; }
            if (basepx) base_drawn += (basepx[i * 4] | basepx[i * 4 + 1] | basepx[i * 4 + 2]) != 0;
            if (depthpx) depth_drawn += depthpx[i] != 0.0f;
        }
        if (basepx)
            say( "  base:   %7u of %u pixels drawn (want %u), centre rgba16f %04x %04x %04x %04x\n", base_drawn, n, want,
                 basepx[centre * 4], basepx[centre * 4 + 1], basepx[centre * 4 + 2], basepx[centre * 4 + 3] );
        if (depthpx)
            say( "  odepth: %7u of %u pixels drawn (want %u), centre %g (want 1/w = 0.1)\n", depth_drawn, n, want, depthpx[centre] );
        if (outpx)
        {
            say( "  output: %7u of %u pixels drawn, %u white (want %u), centre %08x, corner %08x\n", out_drawn, n, out_white, want,
                 outpx[centre], outpx[0] );
            say( "  VF3 would decide: %s\n", out_drawn >= n / 100 ? "the GPU draws the 3D" : "no 3D on the GPU (fewer than 1% drawn)" );
            if (out_white != want) { say( "  output: WRONG\n" ); failed++; }
        }
    }
    if (!failed)
        failed += vf3_textures( dev, tex, buf, pipe[P_OPQ], pipe[P_OPQ_Q], pipe[P_OPQ_L], pipe[P_OUT], sampler );

done:
    free( outpx );
    free( basepx );
    free( depthpx );
    if (tb) p_SDL_ReleaseGPUTransferBuffer( dev, tb );
    if (sampler) p_SDL_ReleaseGPUSampler( dev, sampler );
    for (i = 0; i < NPIPES; i++) if (pipe[i]) p_SDL_ReleaseGPUGraphicsPipeline( dev, pipe[i] );
    for (i = 0; i < NSHADERS; i++) if (sh[i]) p_SDL_ReleaseGPUShader( dev, sh[i] );
    say( "  VF3's probe: %s\n", failed ? "FAILED" : "PASSED" );
    return failed;
}

/* ---- part 1, then part 2 on the same device ---- */

static int run( const char *driver, const char *shader_folder )
{
    int failed = 0;
    SDL_Window *win = NULL;
    SDL_Renderer *ren = NULL;
    SDL_GPUDevice *dev = NULL, *own = NULL;
    SDL_GPUTexture *tex[TX_NTEX] = {0};
    SDL_GPUBuffer *buf[NBUF] = {0};
    SDL_GPUTransferBuffer *up = NULL, *down = NULL;
    SDL_GPUTextureFormat ds_format = SDL_GPU_TEXTUREFORMAT_INVALID;
    static const SDL_GPUTextureFormat ds_try[2] = { SDL_GPU_TEXTUREFORMAT_D32_FLOAT_S8_UINT, SDL_GPU_TEXTUREFORMAT_D24_UNORM_S8_UINT };
    unsigned i;

    say( "%s:\n", driver );
    p_SDL_ClearError();
    p_SDL_SetHint( SDL_HINT_GPU_DRIVER, driver );
    if (getenv( "SDLGPU64_DEVICE_ONLY" ))
    {
        /* the host test (no window system there): the device alone, as SDL's gpu renderer makes it */
        STEP( (own = dev = p_SDL_CreateGPUDevice( SDL_GPU_SHADERFORMAT_SPIRV | SDL_GPU_SHADERFORMAT_DXIL, false, driver )) != NULL,
              "SDL_CreateGPUDevice (no window)" );
    }
    else
    {
        STEP( (win = p_SDL_CreateWindow( "sdlgpu64", 640, 480, 0 )) != NULL, "SDL_CreateWindow" );
        if (!win) goto done;
        STEP( (ren = p_SDL_CreateRenderer( win, "gpu" )) != NULL, "SDL_CreateRenderer(gpu)" );
        if (!ren) goto done;
        dev = p_SDL_GetGPURendererDevice( ren );
        STEP( dev != NULL, "SDL_GetGPURendererDevice" );
    }
    if (!dev) goto done;
    say( "  device driver %s, shader formats %#x\n", p_SDL_GetGPUDeviceDriver( dev ), (unsigned)p_SDL_GetGPUShaderFormats( dev ) );
    for (i = 0; i < 2 && ds_format == SDL_GPU_TEXTUREFORMAT_INVALID; i++)
        if (p_SDL_GPUTextureSupportsFormat( dev, ds_try[i], SDL_GPU_TEXTURETYPE_2D, SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET ))
            ds_format = ds_try[i];
    say( "  depth/stencil format %d\n", (int)ds_format );

    /* make_targets: base, t1, t2 (RGBA16F), odepth (R32F), ds, out (RGBA8) */
    p_SDL_WaitForGPUIdle( dev );
    {
        static const char *const names[TX_NTEX] = { "texture base RGBA16F", "texture t1 RGBA16F", "texture t2 RGBA16F",
                                                 "texture odepth R32F", "texture ds", "texture out RGBA8" };
        const SDL_GPUTextureUsageFlags ct = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
        const SDL_GPUTextureFormat formats[TX_NTEX] = { SDL_GPU_TEXTUREFORMAT_R16G16B16A16_FLOAT, SDL_GPU_TEXTUREFORMAT_R16G16B16A16_FLOAT,
                                                     SDL_GPU_TEXTUREFORMAT_R16G16B16A16_FLOAT, SDL_GPU_TEXTUREFORMAT_R32_FLOAT, ds_format,
                                                     SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM };
        for (i = 0; i < TX_NTEX; i++)
        {
            SDL_GPUTextureCreateInfo ci = {0};
            ci.type = SDL_GPU_TEXTURETYPE_2D;
            ci.format = formats[i];
            ci.usage = i == TX_DS ? SDL_GPU_TEXTUREUSAGE_DEPTH_STENCIL_TARGET : ct;
            ci.width = W;
            ci.height = H;
            ci.layer_count_or_depth = 1;
            ci.num_levels = 1;
            ci.sample_count = SDL_GPU_SAMPLECOUNT_1;
            STEP( (tex[i] = p_SDL_CreateGPUTexture( dev, &ci )) != NULL, names[i] );
        }
    }
    /* ensure_buffer: vertices, draws, viewports; the texture RAM storage buffer of init() */
    {
        static const char *const names[NBUF] = { "buffer vertex", "buffer draws (storage)", "buffer viewports (storage)",
                                                 "buffer texture RAM (storage, 8 MiB)" };
        const SDL_GPUBufferUsageFlags usage[NBUF] = { SDL_GPU_BUFFERUSAGE_VERTEX, SDL_GPU_BUFFERUSAGE_GRAPHICS_STORAGE_READ,
                                                      SDL_GPU_BUFFERUSAGE_GRAPHICS_STORAGE_READ, SDL_GPU_BUFFERUSAGE_GRAPHICS_STORAGE_READ };
        const Uint32 size[NBUF] = { 65536, 65536, 65536, TEXRAM_SIZE };
        for (i = 0; i < NBUF; i++)
        {
            SDL_GPUBufferCreateInfo bi = {0};
            bi.usage = usage[i];
            bi.size = size[i];
            STEP( (buf[i] = p_SDL_CreateGPUBuffer( dev, &bi )) != NULL, names[i] );
        }
    }
    {
        SDL_GPUTransferBufferCreateInfo ti = {0};
        ti.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
        ti.size = 1u << 20;
        STEP( (up = p_SDL_CreateGPUTransferBuffer( dev, &ti )) != NULL, "upload transfer buffer (1 MiB)" );
    }
    if (failed) goto done;
    {
        Uint8 *map = p_SDL_MapGPUTransferBuffer( dev, up, true );
        STEP( map != NULL, "map upload buffer (cycle)" );
        if (!map) goto done;
        memset( map, 0x5a, 1u << 20 );
        p_SDL_UnmapGPUTransferBuffer( dev, up );
    }
    {
        SDL_GPUCommandBuffer *cmd = p_SDL_AcquireGPUCommandBuffer( dev );
        SDL_GPUCopyPass *cp;
        SDL_GPURenderPass *rp;
        SDL_GPUColorTargetInfo c[3];
        SDL_GPUDepthStencilTargetInfo dt;
        STEP( cmd != NULL, "command buffer (render)" );
        if (!cmd) goto done;
        cp = p_SDL_BeginGPUCopyPass( cmd );
        STEP( cp != NULL, "copy pass (uploads)" );
        if (cp)
        {
            for (i = 0; i < 3; i++)
            {
                SDL_GPUTransferBufferLocation src = {0};
                SDL_GPUBufferRegion dst = {0};
                src.transfer_buffer = up;
                src.offset = i * 65536;
                dst.buffer = buf[i];
                dst.size = 65536;
                p_SDL_UploadToGPUBuffer( cp, &src, &dst, false );
            }
            p_SDL_EndGPUCopyPass( cp );
        }
        for (i = 0; i < 3; i++)
        {
            c[i] = colour_target( tex[i], true );
            c[i].clear_color.a = 1.0f;
        }
        memset( &dt, 0, sizeof(dt) );
        dt.texture = tex[TX_DS];
        dt.clear_depth = 1.0f;
        dt.load_op = SDL_GPU_LOADOP_CLEAR;
        dt.store_op = SDL_GPU_STOREOP_DONT_CARE;
        dt.stencil_load_op = SDL_GPU_LOADOP_CLEAR;
        dt.stencil_store_op = SDL_GPU_STOREOP_DONT_CARE;
        rp = p_SDL_BeginGPURenderPass( cmd, c, 3, &dt );
        STEP( rp != NULL, "render pass (3 colour targets + depth)" );
        if (rp) p_SDL_EndGPURenderPass( rp );
        c[0] = colour_target( tex[TX_OUT], true );
        c[0].clear_color.r = c[0].clear_color.g = c[0].clear_color.b = c[0].clear_color.a = 1.0f;
        rp = p_SDL_BeginGPURenderPass( cmd, c, 1, NULL );
        STEP( rp != NULL, "render pass (output cleared white)" );
        if (rp) p_SDL_EndGPURenderPass( rp );
        STEP( p_SDL_SubmitGPUCommandBuffer( cmd ), "submit (render)" );
    }
    {
        SDL_GPUTransferBufferCreateInfo ti = {0};
        SDL_GPUCommandBuffer *cmd;
        SDL_GPUCopyPass *cp;
        SDL_GPUFence *fence;
        const Uint8 *m;
        ti.usage = SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD;
        ti.size = W * H * 4;
        STEP( (down = p_SDL_CreateGPUTransferBuffer( dev, &ti )) != NULL, "download transfer buffer" );
        if (!down) goto done;
        STEP( (cmd = p_SDL_AcquireGPUCommandBuffer( dev )) != NULL, "command buffer (download)" );
        if (!cmd) goto done;
        cp = p_SDL_BeginGPUCopyPass( cmd );
        STEP( cp != NULL, "copy pass (download)" );
        if (cp)
        {
            SDL_GPUTextureRegion src = {0};
            SDL_GPUTextureTransferInfo dst = {0};
            src.texture = tex[TX_OUT];
            src.w = W;
            src.h = H;
            src.d = 1;
            dst.transfer_buffer = down;
            p_SDL_DownloadFromGPUTexture( cp, &src, &dst );
            p_SDL_EndGPUCopyPass( cp );
        }
        fence = p_SDL_SubmitGPUCommandBufferAndAcquireFence( cmd );
        STEP( fence != NULL, "submit (download) with fence" );
        if (!fence) goto done;
        STEP( p_SDL_WaitForGPUFences( dev, true, &fence, 1 ), "wait for the fence" );
        p_SDL_ReleaseGPUFence( dev, fence );
        m = p_SDL_MapGPUTransferBuffer( dev, down, false );
        STEP( m != NULL, "map download buffer" );
        if (m)
        {
            unsigned white = 0, n = W * H;
            for (i = 0; i < n; i++) white += ((const Uint32 *)m)[i] == 0xffffffffu;
            say( "  output read back: %u of %u pixels white, first %08x%s\n", white, n, ((const Uint32 *)m)[0],
                 white == n ? "" : "  <- WRONG" );
            if (white != n) failed++;
            p_SDL_UnmapGPUTransferBuffer( dev, down );
        }
    }
    if (!failed) failed += vf3_probe( dev, shader_folder, ds_format, tex, buf );
done:
    for (i = 0; i < TX_NTEX; i++) if (tex[i]) p_SDL_ReleaseGPUTexture( dev, tex[i] );
    for (i = 0; i < NBUF; i++) if (buf[i]) p_SDL_ReleaseGPUBuffer( dev, buf[i] );
    if (up) p_SDL_ReleaseGPUTransferBuffer( dev, up );
    if (down) p_SDL_ReleaseGPUTransferBuffer( dev, down );
    if (own) p_SDL_DestroyGPUDevice( own );
    if (ren) p_SDL_DestroyRenderer( ren );
    if (win) p_SDL_DestroyWindow( win );
    p_SDL_ResetHint( SDL_HINT_GPU_DRIVER );
    say( "%s: %s (%d failed)\n", driver, failed ? "FAILED" : "PASSED", failed );
    return failed;
}

int main( int argc, char **argv )
{
    char folder[MAX_PATH], self[MAX_PATH], log[MAX_PATH + 16], shaders[MAX_PATH + 16];
    char *slash;
    int failed = 0, i;

#ifdef _WIN32
    GetModuleFileNameA( NULL, self, sizeof(self) );
#else
    if (!realpath( argv[0], self )) snprintf( self, sizeof(self), "%s", argv[0] );
#endif
    if ((slash = strrchr( self, SEP[0] ))) *slash = 0;
    snprintf( log, sizeof(log), "%s" SEP "sdlgpu64.txt", self );
    out = fopen( log, "w" );
    snprintf( folder, sizeof(folder), "%s", argc > 1 ? argv[1] : self );
    if (argc > 2) snprintf( shaders, sizeof(shaders), "%s", argv[2] );
    else snprintf( shaders, sizeof(shaders), "%s" SEP "sdlgpu64-vf3", self );
    say( "sdlgpu64: SDL3 GPU as Virtua Fighter 3 Recomp's start-up check uses it\n" );
    if (!load( folder )) { say( "sdlgpu64: end\n" ); return 1; }
    if (!p_SDL_Init( SDL_INIT_VIDEO )) { say( "SDL_Init failed: %s\n", p_SDL_GetError() ); return 1; }
    {
        /* SDLGPU64_DRIVERS: a comma-separated list instead of both (the host test: vulkan) */
        const char *list = getenv( "SDLGPU64_DRIVERS" );
        static const char *const both[2] = { "direct3d12", "vulkan" };
        char copy[64], *name, *rest;
        if (list && *list)
        {
            snprintf( copy, sizeof(copy), "%s", list );
            for (name = copy; name; name = rest)
            {
                if ((rest = strchr( name, ',' ))) *rest++ = 0;
                failed += run( name, shaders );
            }
        }
        else for (i = 0; i < 2; i++) failed += run( both[i], shaders );
    }
    p_SDL_Quit();
    say( "sdlgpu64: %s\n", failed ? "FAILED" : "PASSED" );
    if (out) fclose( out );
    return failed != 0;
}
