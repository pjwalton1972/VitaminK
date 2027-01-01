// SPDX-License-Identifier: GPL-3.0-or-later
// Draws small things with SceGxm and says what colours came out, on a real Vita
// and in the emulator. SEEN is whatever the system did: compare the two files.
// Results go to ux0:data/vitamink-graphics/results.txt (and the screen).
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include <malloc.h>
#include <psp2/ctrl.h>
#include <psp2/gxm.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/clib.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/message_dialog.h>
#include <psp2/ime_dialog.h>
#include <psp2/net/net.h>
#include <psp2/net/netctl.h>
#include <psp2/sysmodule.h>
#include "screen.h"
#include "programs.h"

static int passed, failed; 
// Every line's saved as it comes, in case the next thing is a crash. If nothing comes for a while, something's stuck, and that's the end of it.
static volatile unsigned lines; static volatile bool patient;
static void keep(const char* b, bool first = false) { int f = sceIoOpen("ux0:data/vitamink-graphics/results.txt", SCE_O_WRONLY | SCE_O_CREAT | (first ? SCE_O_TRUNC : SCE_O_APPEND), 0777); if (f >= 0) { sceIoWrite(f, b, strlen(b)); sceIoClose(f); } }
static void out(const char* f, ...) { char b[256]; va_list a; va_start(a, f); vsnprintf(b, sizeof b - 1, f, a); va_end(a); screen_line(b); sceClibPrintf("%s\n", b); strcat(b, "\n"); keep(b); lines = lines + 1; }
static int watch(SceSize, void*) {
    unsigned last = lines; for (int quiet = 0;; quiet++) { sceKernelDelayThread(1000000); if (last != lines || patient) { last = lines; quiet = 0; } if (quiet == 20) { out("STUCK: nothing for 20 seconds, so stopping"); sceKernelDelayThread(3000000); sceKernelExitProcess(0); } }
}
static void check(const char* name, bool ok) { ok ? passed++ : failed++; out("%s  %s", ok ? "PASS" : "FAIL", name); }
static void seen(const char* name, unsigned v) { out("SEEN  %-44s %08x", name, v); }

// ---- Setting up
constexpr int W = 64, H = 64;
static SceGxmContext* ctx; static SceGxmShaderPatcher* patcher; static SceGxmRenderTarget* target; static SceGxmSyncObject* sync_a; static SceGxmSyncObject* sync_b;
static SceGxmDepthStencilSurface depth; static unsigned* image; static unsigned char* pool; static unsigned pool_at; static unsigned short* indices;
static volatile int flips; static volatile unsigned flip_data;
static void* gpu(unsigned size, unsigned align = 64) { pool_at = (pool_at + align - 1) & ~(align - 1); void* p = pool + pool_at; pool_at += size; if (pool_at > 0x800000) { sceClibPrintf("FAIL  no room\n"); pool_at = 0; p = pool; } return p; }
static void* block(unsigned type, unsigned size) { void* p = nullptr; int b = sceKernelAllocMemBlock("graphics", type, size, nullptr); sceKernelGetMemBlockBase(b, &p); return p; }
static void* host_get(void*, unsigned n) { return malloc(n); }
static void host_put(void*, void* p) { free(p); }
static void on_flip(const void* d) { flip_data = *static_cast<const unsigned*>(d); sceDisplayWaitVblankStart(); flips = flips + 1; }

struct ColorVertex { float x, y; unsigned color; }; struct TextureVertex { float x, y, u, v; float r, g, b, a; };
static SceGxmVertexProgram *clear_vp, *color_vp, *texture_vp; static SceGxmFragmentProgram *clear_fp, *color_fp, *texture_fp, *add_fp, *blend_fp, *sub_fp, *red_fp, *max_fp;
static int trouble(const char* what, int r) { if (r) out("SEEN  %-44s %08x", what, r); return r; }
static SceGxmShaderPatcherId id_of(const unsigned char* g) { // each one's told to the patcher once
    static std::vector<std::pair<const unsigned char*, SceGxmShaderPatcherId>> known; for (auto& k : known) if (k.first == g) return k.second;
    SceGxmShaderPatcherId i = nullptr; if (!trouble("a shader that isn't wanted", sceGxmProgramCheck((const SceGxmProgram*)g)) && !trouble("a shader the patcher won't have", sceGxmShaderPatcherRegisterProgram(patcher, (const SceGxmProgram*)g, &i))) known.push_back({g, i}); return i;
}
static unsigned reg(const unsigned char* g, const char* n) { return sceGxmProgramParameterGetResourceIndex(sceGxmProgramFindParameterByName((const SceGxmProgram*)g, n)); }
static SceGxmFragmentProgram* fragment(const unsigned char* g, const unsigned char* v, unsigned mask, unsigned func, unsigned src, unsigned dst) {
    SceGxmBlendInfo b{}; b.colorMask = mask; b.colorFunc = b.alphaFunc = func; b.colorSrc = b.alphaSrc = src; b.colorDst = b.alphaDst = dst;
    SceGxmFragmentProgram* f = nullptr; char n[64]; snprintf(n, sizeof n, "no program: mask %x func %d from %d onto %d", mask, func, src, dst); trouble(n, sceGxmShaderPatcherCreateFragmentProgram(patcher, id_of(g), SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4, SCE_GXM_MULTISAMPLE_NONE, func == 99 ? nullptr : &b, (const SceGxmProgram*)v, &f)); return f;
}
static void start() {
    SceGxmInitializeParams ip{}; ip.displayQueueMaxPendingCount = 2; ip.displayQueueCallback = on_flip; ip.displayQueueCallbackDataSize = 4; ip.parameterBufferSize = SCE_GXM_DEFAULT_PARAMETER_BUFFER_SIZE;
    check("sceGxmInitialize", sceGxmInitialize(&ip) == 0);
    pool = (unsigned char*)block(SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW, 0x800000); sceGxmMapMemory(pool, 0x800000, SCE_GXM_MEMORY_ATTRIB_RW);
    SceGxmContextParams cp{}; cp.hostMem = malloc(SCE_GXM_MINIMUM_CONTEXT_HOST_MEM_SIZE); cp.hostMemSize = SCE_GXM_MINIMUM_CONTEXT_HOST_MEM_SIZE;
    auto ring = [](void*& p, SceSize& n, unsigned size) { p = block(SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, size); n = size; sceGxmMapMemory(p, size, SCE_GXM_MEMORY_ATTRIB_READ); };
    ring(cp.vdmRingBufferMem, cp.vdmRingBufferMemSize, SCE_GXM_DEFAULT_VDM_RING_BUFFER_SIZE); ring(cp.vertexRingBufferMem, cp.vertexRingBufferMemSize, SCE_GXM_DEFAULT_VERTEX_RING_BUFFER_SIZE); ring(cp.fragmentRingBufferMem, cp.fragmentRingBufferMemSize, SCE_GXM_DEFAULT_FRAGMENT_RING_BUFFER_SIZE);
    cp.fragmentUsseRingBufferMem = block(SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, SCE_GXM_DEFAULT_FRAGMENT_USSE_RING_BUFFER_SIZE); cp.fragmentUsseRingBufferMemSize = SCE_GXM_DEFAULT_FRAGMENT_USSE_RING_BUFFER_SIZE;
    sceGxmMapFragmentUsseMemory(cp.fragmentUsseRingBufferMem, cp.fragmentUsseRingBufferMemSize, &cp.fragmentUsseRingBufferOffset);
    check("sceGxmCreateContext", sceGxmCreateContext(&cp, &ctx) == 0);
    SceGxmShaderPatcherParams pp{}; pp.hostAllocCallback = host_get; pp.hostFreeCallback = host_put; pp.bufferMem = block(SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, 0x10000); pp.bufferMemSize = 0x10000; sceGxmMapMemory(pp.bufferMem, 0x10000, SCE_GXM_MEMORY_ATTRIB_RW);
    pp.vertexUsseMem = block(SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, 0x10000); pp.vertexUsseMemSize = 0x10000; sceGxmMapVertexUsseMemory(pp.vertexUsseMem, 0x10000, &pp.vertexUsseOffset);
    pp.fragmentUsseMem = block(SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, 0x10000); pp.fragmentUsseMemSize = 0x10000; sceGxmMapFragmentUsseMemory(pp.fragmentUsseMem, 0x10000, &pp.fragmentUsseOffset);
    check("sceGxmShaderPatcherCreate", sceGxmShaderPatcherCreate(&pp, &patcher) == 0);
    SceGxmRenderTargetParams tp{}; tp.width = W; tp.height = H; tp.scenesPerFrame = 1; tp.driverMemBlock = -1; check("sceGxmCreateRenderTarget", sceGxmCreateRenderTarget(&tp, &target) == 0);
    sceGxmSyncObjectCreate(&sync_a); sceGxmSyncObjectCreate(&sync_b);
    image = (unsigned*)gpu(W * H * 4, 4096); sceGxmDepthStencilSurfaceInit(&depth, SCE_GXM_DEPTH_STENCIL_FORMAT_S8D24, SCE_GXM_DEPTH_STENCIL_SURFACE_TILED, W, gpu(W * H * 4, 4096), nullptr);
    indices = (unsigned short*)gpu(512, 64); for (int i = 0; i < 256; i++) indices[i] = i;

    SceGxmVertexAttribute a[3]{}; SceGxmVertexStream s{};
    a[0] = {0, 0, SCE_GXM_ATTRIBUTE_FORMAT_F32, 2, (unsigned short)reg(clear_v, "aPosition")}; s = {8, SCE_GXM_INDEX_SOURCE_INDEX_16BIT}; trouble("no vertex program: clear_vp", sceGxmShaderPatcherCreateVertexProgram(patcher, id_of(clear_v), a, 1, &s, 1, &clear_vp));
    a[0] = {0, 0, SCE_GXM_ATTRIBUTE_FORMAT_F32, 2, (unsigned short)reg(color_v, "aPosition")}; a[1] = {0, 8, SCE_GXM_ATTRIBUTE_FORMAT_U8N, 4, (unsigned short)reg(color_v, "aColor")}; s.stride = sizeof(ColorVertex); trouble("no vertex program: color_vp", sceGxmShaderPatcherCreateVertexProgram(patcher, id_of(color_v), a, 2, &s, 1, &color_vp));
    a[0] = {0, 0, SCE_GXM_ATTRIBUTE_FORMAT_F32, 2, (unsigned short)reg(texture_v, "aPosition")}; a[1] = {0, 8, SCE_GXM_ATTRIBUTE_FORMAT_F32, 2, (unsigned short)reg(texture_v, "aTexcoord")}; a[2] = {0, 16, SCE_GXM_ATTRIBUTE_FORMAT_F32, 4, (unsigned short)reg(texture_v, "aColor")}; s.stride = sizeof(TextureVertex);
    trouble("no vertex program: texture_vp", sceGxmShaderPatcherCreateVertexProgram(patcher, id_of(texture_v), a, 3, &s, 1, &texture_vp));
    clear_fp = fragment(clear_f, clear_v, 0, 99, 0, 0); color_fp = fragment(color_f, color_v, 0, 99, 0, 0); texture_fp = fragment(texture_f, texture_v, 0, 99, 0, 0);
    add_fp = fragment(color_f, color_v, SCE_GXM_COLOR_MASK_ALL, SCE_GXM_BLEND_FUNC_ADD, SCE_GXM_BLEND_FACTOR_ONE, SCE_GXM_BLEND_FACTOR_ONE);
    blend_fp = fragment(color_f, color_v, SCE_GXM_COLOR_MASK_ALL, SCE_GXM_BLEND_FUNC_ADD, SCE_GXM_BLEND_FACTOR_SRC_ALPHA, SCE_GXM_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA);
    sub_fp = fragment(color_f, color_v, SCE_GXM_COLOR_MASK_ALL, SCE_GXM_BLEND_FUNC_SUBTRACT, SCE_GXM_BLEND_FACTOR_ONE, SCE_GXM_BLEND_FACTOR_ONE);
    max_fp = fragment(color_f, color_v, SCE_GXM_COLOR_MASK_ALL, SCE_GXM_BLEND_FUNC_MAX, SCE_GXM_BLEND_FACTOR_ONE, SCE_GXM_BLEND_FACTOR_ONE);
    red_fp = fragment(color_f, color_v, SCE_GXM_COLOR_MASK_R | SCE_GXM_COLOR_MASK_A, SCE_GXM_BLEND_FUNC_NONE, 0, 0);
    check("shader programs", clear_vp && color_vp && texture_vp && clear_fp && color_fp && texture_fp && add_fp && blend_fp && sub_fp && max_fp && red_fp);
}
// ---- Drawing
static void begin(unsigned format = SCE_GXM_COLOR_FORMAT_U8U8U8U8_ABGR, SceGxmColorSurfaceType type = SCE_GXM_COLOR_SURFACE_LINEAR) {
    static SceGxmColorSurface s; sceGxmColorSurfaceInit(&s, (SceGxmColorFormat)format, type, SCE_GXM_COLOR_SURFACE_SCALE_NONE, SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT, W, H, W, image);
    sceGxmBeginScene(ctx, 0, target, nullptr, nullptr, nullptr, &s, &depth);
}
static void end() { sceGxmEndScene(ctx, nullptr, nullptr); sceGxmFinish(ctx); }
static const float identity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
static void use(SceGxmVertexProgram* v, SceGxmFragmentProgram* f, const unsigned char* vg) { sceGxmSetVertexProgram(ctx, v); sceGxmSetFragmentProgram(ctx, f); void* u; if (v != clear_vp) { sceGxmReserveVertexDefaultUniformBuffer(ctx, &u); sceGxmSetUniformDataF(u, sceGxmProgramFindParameterByName((const SceGxmProgram*)vg, "wvp"), 0, 16, identity); } }
static void clear(float r, float g, float b, float a) {
    static float* v = nullptr; if (!v) { v = (float*)gpu(24); const float t[6] = {-1, -1, 3, -1, -1, 3}; memcpy(v, t, 24); }
    use(clear_vp, clear_fp, clear_v); void* u; sceGxmReserveFragmentDefaultUniformBuffer(ctx, &u); const float c[4] = {r, g, b, a}; sceGxmSetUniformDataF(u, sceGxmProgramFindParameterByName((const SceGxmProgram*)clear_f, "uClearColor"), 0, 4, c);
    sceGxmSetVertexStream(ctx, 0, v); sceGxmDraw(ctx, SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, indices, 3);
}
// Clip coordinates; the points go round the way they're listed
static void shape(SceGxmPrimitiveType prim, std::vector<ColorVertex> v, SceGxmFragmentProgram* f = nullptr) {
    auto* p = (ColorVertex*)gpu(v.size() * sizeof v[0]); memcpy(p, v.data(), v.size() * sizeof v[0]); use(color_vp, f ? f : color_fp, color_v); sceGxmSetVertexStream(ctx, 0, p); sceGxmDraw(ctx, prim, SCE_GXM_INDEX_FORMAT_U16, indices, v.size());
}
static void box(float x0, float y0, float x1, float y1, unsigned c, SceGxmFragmentProgram* f = nullptr) { shape(SCE_GXM_PRIMITIVE_TRIANGLE_STRIP, {{x0, y1, c}, {x1, y1, c}, {x0, y0, c}, {x1, y0, c}}, f); }
static unsigned at(int x, int y) { return image[y * W + x]; }
static void fill(unsigned v) { for (int i = 0; i < W * H; i++) image[i] = v; }

static void drawing() {
    begin(); clear(1, 0.5f, 0.25f, 1); end(); seen("clear to 1, .5, .25, 1", at(5, 5)); check("a clear reaches every corner", at(0, 0) == at(5, 5) && at(63, 63) == at(5, 5) && at(63, 0) == at(5, 5));
    fill(0xFF123456); begin(); box(-0.5f, -0.5f, 0.5f, 0.5f, 0xFF0000FF); end(); seen("what was there before, outside", at(2, 2)); seen("a red box, inside", at(32, 32));
    fill(0); begin(); box(-1, 0, 0, 1, 0xFF00FF00); end(); seen("y up, x left: top left", at(10, 10)); seen("y up, x left: bottom right", at(50, 50));
    int n = 0; for (int i = 0; i < W * H; i++) n += at(i % W, i / W) != 0; seen("pixels in a quarter", n);
    fill(0); begin(); shape(SCE_GXM_PRIMITIVE_TRIANGLES, {{-1, -1, 0xFF0000FF}, {1, -1, 0xFF00FF00}, {-1, 1, 0xFFFF0000}}); end(); n = 0; for (int i = 0; i < W * H; i++) n += at(i % W, i / W) != 0;
    seen("pixels in a triangle", n); seen("blended corners", at(20, 42)); 
    const std::vector<ColorVertex> cw = {{-1, 1, ~0u}, {1, 1, ~0u}, {1, -1, ~0u}}, ccw = {{-1, 1, ~0u}, {1, -1, ~0u}, {1, 1, ~0u}};
    for (int mode = 0; mode < 3; mode++) for (int w = 0; w < 2; w++) { fill(0); begin(); sceGxmSetCullMode(ctx, (SceGxmCullMode)mode); shape(SCE_GXM_PRIMITIVE_TRIANGLES, w ? ccw : cw); sceGxmSetCullMode(ctx, SCE_GXM_CULL_NONE); end(); char b[64]; snprintf(b, sizeof b, "cull %s, a triangle going %s", mode == 0 ? "none" : mode == 1 ? "CW" : "CCW", w ? "anticlockwise" : "clockwise"); seen(b, at(48, 16)); }
    fill(0); begin(); shape(SCE_GXM_PRIMITIVE_TRIANGLE_FAN, {{-1, -1, ~0u}, {-1, 1, ~0u}, {1, 1, ~0u}, {1, -1, ~0u}}); end(); seen("a fan", at(60, 60));
    fill(0); begin(); sceGxmSetFrontPolygonMode(ctx, SCE_GXM_POLYGON_MODE_LINE); shape(SCE_GXM_PRIMITIVE_LINES, {{-1, 0.0156f, ~0u}, {1, 0.0156f, ~0u}}); sceGxmSetFrontPolygonMode(ctx, SCE_GXM_POLYGON_MODE_TRIANGLE_FILL); end(); n = 0; for (int i = 0; i < W * H; i++) n += at(i % W, i / W) != 0; seen("pixels in a line", n);

    // The viewport and clipping, and whether they last from one scene to the next
    fill(0); begin(); sceGxmSetViewport(ctx, 16, 16, 16, -16, 0.5f, 0.5f); box(-1, -1, 1, 1, ~0u); end(); seen("viewport a quarter: inside", at(20, 20)); seen("viewport a quarter: outside", at(40, 40));
    fill(0); begin(); box(-1, -1, 1, 1, ~0u); end(); seen("the next scene's viewport: is it the whole?", at(40, 40));
    sceGxmSetViewport(ctx, 32, 32, 32, -32, 0.5f, 0.5f);
    fill(0); begin(); sceGxmSetRegionClip(ctx, SCE_GXM_REGION_CLIP_OUTSIDE, 0, 0, 31, 31); box(-1, -1, 1, 1, ~0u); end(); seen("region clip: inside", at(20, 20)); seen("region clip: outside", at(40, 40));
    fill(0); begin(); box(-1, -1, 1, 1, ~0u); end(); seen("the next scene's clip: is it the whole?", at(40, 40));
    sceGxmSetRegionClip(ctx, SCE_GXM_REGION_CLIP_OUTSIDE, 0, 0, 63, 63);

    // The mask: covered everywhere, then a hole in it, which is all that gets drawn on; and then all of it again
    { SceGxmFragmentProgram* mask = nullptr; int r = sceGxmShaderPatcherCreateMaskUpdateFragmentProgram(patcher, &mask); auto test = [](SceGxmStencilFunc f) { sceGxmSetFrontStencilFunc(ctx, f, SCE_GXM_STENCIL_OP_KEEP, SCE_GXM_STENCIL_OP_KEEP, SCE_GXM_STENCIL_OP_KEEP, 0xFF, 0xFF); };
        fill(0); begin(); test(SCE_GXM_STENCIL_FUNC_NEVER); box(-1, -1, 1, 1, 0xFF0000FF, mask); test(SCE_GXM_STENCIL_FUNC_ALWAYS); box(-.5f, -.5f, .5f, .5f, 0xFF0000FF, mask); box(-1, -1, 1, 1, 0xFF00FF00); end();
        check("the mask keeps drawing to a hole in it", r == 0 && at(W / 2, H / 2) == 0xFF00FF00 && at(2, 2) == 0 && at(W - 3, H / 2) == 0);
        fill(0); begin(); box(-1, -1, 1, 1, 0xFF00FF00); end(); check("and lasts only as long as the scene", at(2, 2) == 0xFF00FF00 && at(W / 2, H / 2) == 0xFF00FF00); }
    // Stencil, as SDL clips with it
    auto stencil = [](SceGxmStencilFunc f, SceGxmStencilOp o) { sceGxmSetFrontStencilFunc(ctx, f, o, o, o, 0xFF, 0xFF); };
    fill(0); begin(); sceGxmSetFrontStencilRef(ctx, 1); stencil(SCE_GXM_STENCIL_FUNC_NEVER, SCE_GXM_STENCIL_OP_ZERO); box(-1, -1, 1, 1, 0xFF0000FF); stencil(SCE_GXM_STENCIL_FUNC_NEVER, SCE_GXM_STENCIL_OP_REPLACE); box(-0.5f, -0.5f, 0.5f, 0.5f, 0xFF0000FF);
    stencil(SCE_GXM_STENCIL_FUNC_EQUAL, SCE_GXM_STENCIL_OP_KEEP); box(-1, -1, 1, 1, 0xFF00FF00); stencil(SCE_GXM_STENCIL_FUNC_ALWAYS, SCE_GXM_STENCIL_OP_KEEP); end(); seen("stencil: inside", at(32, 32)); seen("stencil: outside", at(4, 4));
    // Depth: everything SDL's shaders draw is at the same distance
    fill(0); begin(); sceGxmSetFrontDepthFunc(ctx, SCE_GXM_DEPTH_FUNC_LESS); box(-1, -1, 1, 1, 0xFF0000FF); box(-1, -1, 1, 1, 0xFF00FF00); sceGxmSetFrontDepthFunc(ctx, SCE_GXM_DEPTH_FUNC_LESS_EQUAL); end(); seen("the same distance again, with LESS", at(32, 32));
    fill(0); begin(); box(-1, -1, 1, 1, 0xFF0000FF); box(-1, -1, 1, 1, 0xFF00FF00); end(); seen("the same distance again, with LESS_EQUAL", at(32, 32));

    struct { const char* n; SceGxmFragmentProgram* f; } b[] = {{"add", add_fp}, {"blend by alpha", blend_fp}, {"subtract", sub_fp}, {"the larger", max_fp}, {"red and alpha only", red_fp}};
    for (auto& t : b) { if (!t.f) continue; fill(0x40302010); begin(); box(-1, -1, 1, 1, 0x80C08020, t.f); end(); char n[64]; snprintf(n, sizeof n, "20 80 C0 80 onto 10 20 30 40: %s", t.n); seen(n, at(32, 32)); }
    const struct { const char* n; unsigned f; int px; } fm[] = {{"ARGB", SCE_GXM_COLOR_FORMAT_U8U8U8U8_ARGB, 4}, {"RGBA", SCE_GXM_COLOR_FORMAT_U8U8U8U8_RGBA, 4}, {"BGRA", SCE_GXM_COLOR_FORMAT_U8U8U8U8_BGRA, 4}, {"565 BGR", SCE_GXM_COLOR_FORMAT_U5U6U5_BGR, 2}, {"565 RGB", SCE_GXM_COLOR_FORMAT_U5U6U5_RGB, 2}, {"1555 ABGR", SCE_GXM_COLOR_FORMAT_U1U5U5U5_ABGR, 2}, {"5551 RGBA", SCE_GXM_COLOR_FORMAT_U5U5U5U1_RGBA, 2}, {"4444 ABGR", SCE_GXM_COLOR_FORMAT_U4U4U4U4_ABGR, 2}, {"4444 RGBA", SCE_GXM_COLOR_FORMAT_U4U4U4U4_RGBA, 2}};
    for (auto& t : fm) { fill(0); begin(t.f); clear(0.2f, 0.4f, 0.8f, 1); end(); char n[64]; snprintf(n, sizeof n, ".2 .4 .8 1 drawn as %s", t.n); seen(n, t.px == 2 ? ((unsigned short*)image)[0] : image[0]); }
    for (int t = 0; t < 3; t++) { fill(0); begin(SCE_GXM_COLOR_FORMAT_U8U8U8U8_ABGR, (SceGxmColorSurfaceType)(t << 26)); shape(SCE_GXM_PRIMITIVE_TRIANGLE_STRIP, {{-1, 1, 0xFF000000}, {1, 1, 0xFF0000FF}, {-1, -1, 0xFF00FF00}, {1, -1, 0xFF00FFFF}}); end(); seen(t == 0 ? "a slope of colours, in rows: pixel 100" : t == 1 ? "... in tiles: pixel 100" : "... swizzled: pixel 100", image[100]); }
}
static unsigned char *pixels, *texels; static SceGxmTexture tx;
static unsigned sample(float u, float v) { // the colour at one place
    fill(0); auto* p = (TextureVertex*)gpu(4 * sizeof(TextureVertex)); const TextureVertex t[4] = {{-1, 1, u, v, 1, 1, 1, 1}, {1, 1, u, v, 1, 1, 1, 1}, {-1, -1, u, v, 1, 1, 1, 1}, {1, -1, u, v, 1, 1, 1, 1}}; memcpy(p, t, sizeof t);
    begin(); use(texture_vp, texture_fp, texture_v); sceGxmSetFragmentTexture(ctx, 0, &tx); sceGxmSetVertexStream(ctx, 0, p); sceGxmDraw(ctx, SCE_GXM_PRIMITIVE_TRIANGLE_STRIP, SCE_GXM_INDEX_FORMAT_U16, indices, 4); end(); return at(32, 32);
}
static void words(const char* n) { unsigned w[4]; memcpy(w, &tx, 16); out("SEEN  %-28s %08x %08x %s %08x", n, w[0], w[1], (w[2] & ~3u) == (unsigned)(uintptr_t)texels ? "address " : "elsewhere", w[3] & ~0x3FFFFFFu); }
static void textures() {
    texels = pixels = (unsigned char*)gpu(0x10000, 256); for (int i = 0; i < 0x10000; i++) pixels[i] = (unsigned char)(i * 37 + (i >> 8) * 11 + 5);
    const struct { const char* n; unsigned f; } fm[] = {{"U8 R", SCE_GXM_TEXTURE_FORMAT_U8_R}, {"U8 000R", SCE_GXM_TEXTURE_FORMAT_U8_000R}, {"U8 111R", SCE_GXM_TEXTURE_FORMAT_U8_111R}, {"U8 RRRR", SCE_GXM_TEXTURE_FORMAT_U8_RRRR}, {"U8 0RRR", SCE_GXM_TEXTURE_FORMAT_U8_0RRR}, {"U8 1RRR", SCE_GXM_TEXTURE_FORMAT_U8_1RRR}, {"U8 R000", SCE_GXM_TEXTURE_FORMAT_U8_R000}, {"U8 R111", SCE_GXM_TEXTURE_FORMAT_U8_R111}, {"S8 R", SCE_GXM_TEXTURE_FORMAT_S8_R},
        {"U4U4U4U4 ABGR", SCE_GXM_TEXTURE_FORMAT_U4U4U4U4_ABGR}, {"U4U4U4U4 RGBA", SCE_GXM_TEXTURE_FORMAT_U4U4U4U4_RGBA}, {"U8U3U3U2", SCE_GXM_TEXTURE_FORMAT_U8U3U3U2_ARGB}, {"U1U5U5U5 ABGR", SCE_GXM_TEXTURE_FORMAT_U1U5U5U5_ABGR}, {"U1U5U5U5 ARGB", SCE_GXM_TEXTURE_FORMAT_U1U5U5U5_ARGB}, {"U5U5U5U1 RGBA", SCE_GXM_TEXTURE_FORMAT_U5U5U5U1_RGBA}, {"U5U5U5U1 BGRA", SCE_GXM_TEXTURE_FORMAT_U5U5U5U1_BGRA}, {"U5U6U5 BGR", SCE_GXM_TEXTURE_FORMAT_U5U6U5_BGR}, {"U5U6U5 RGB", SCE_GXM_TEXTURE_FORMAT_U5U6U5_RGB},
        {"U8U8 GR", SCE_GXM_TEXTURE_FORMAT_U8U8_GR}, {"U8U8 00GR", SCE_GXM_TEXTURE_FORMAT_U8U8_00GR}, {"U8U8 GRRR", SCE_GXM_TEXTURE_FORMAT_U8U8_GRRR}, {"U8U8 RGGG", SCE_GXM_TEXTURE_FORMAT_U8U8_RGGG}, {"U8U8 GRGR", SCE_GXM_TEXTURE_FORMAT_U8U8_GRGR}, {"U8U8 00RG", SCE_GXM_TEXTURE_FORMAT_U8U8_00RG}, {"U16 R", SCE_GXM_TEXTURE_FORMAT_U16_R}, {"F32 R", SCE_GXM_TEXTURE_FORMAT_F32_R},
        {"U8U8U8U8 ABGR", SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR}, {"U8U8U8U8 ARGB", SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ARGB}, {"U8U8U8U8 RGBA", SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_RGBA}, {"U8U8U8U8 BGRA", SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_BGRA}, {"X8U8U8U8 1BGR", SCE_GXM_TEXTURE_FORMAT_X8U8U8U8_1BGR}, {"U8U8U8X8 RGB1", SCE_GXM_TEXTURE_FORMAT_U8U8U8X8_RGB1}, {"U2U10U10U10 ABGR", SCE_GXM_TEXTURE_FORMAT_U2U10U10U10_ABGR}, {"U8U8U8 BGR", SCE_GXM_TEXTURE_FORMAT_U8U8U8_BGR}, {"U8U8U8 RGB", SCE_GXM_TEXTURE_FORMAT_U8U8U8_RGB}};
    for (auto& t : fm) { sceGxmTextureInitLinear(&tx, pixels, (SceGxmTextureFormat)t.f, 16, 8, 1); char n[64]; snprintf(n, sizeof n, "texture %s, linear, at 3, 2", t.n); seen(n, sample(3.5f / 16, 2.5f / 8)); }
    unsigned* pal = (unsigned*)gpu(1024, 256); for (int i = 0; i < 256; i++) pal[i] = 0xFF000000 | i * 0x010203;
    sceGxmTextureInitLinear(&tx, pixels, SCE_GXM_TEXTURE_FORMAT_P8_ABGR, 16, 8, 1); sceGxmTextureSetPalette(&tx, pal); seen("texture P8 ABGR", sample(3.5f / 16, 2.5f / 8)); sceGxmTextureInitLinear(&tx, pixels, SCE_GXM_TEXTURE_FORMAT_P4_ABGR, 16, 8, 1); sceGxmTextureSetPalette(&tx, pal); seen("texture P4 ABGR", sample(3.5f / 16, 2.5f / 8));
    const unsigned F = SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR;
    sceGxmTextureInitSwizzled(&tx, pixels, (SceGxmTextureFormat)F, 16, 8, 1); words("swizzled 16 x 8"); seen("swizzled at 3, 2", sample(3.5f / 16, 2.5f / 8)); seen("swizzled at 13, 6", sample(13.5f / 16, 6.5f / 8));
    sceGxmTextureInitSwizzled(&tx, pixels, (SceGxmTextureFormat)F, 8, 32, 1); seen("swizzled 8 x 32 at 5, 21", sample(5.5f / 8, 21.5f / 32));
    sceGxmTextureInitTiled(&tx, pixels, (SceGxmTextureFormat)F, 64, 64, 1); words("tiled 64 x 64"); seen("tiled at 37, 35", sample(37.5f / 64, 35.5f / 64));
    sceGxmTextureInitLinear(&tx, pixels, (SceGxmTextureFormat)F, 13, 9, 1); words("linear 13 x 9"); seen("linear 13 x 9 at 3, 2", sample(3.5f / 13, 2.5f / 9));
    sceGxmTextureInitLinearStrided(&tx, pixels, (SceGxmTextureFormat)F, 13, 9, 80); words("strided 13 x 9, 80 bytes"); seen("strided at 3, 2", sample(3.5f / 13, 2.5f / 9)); seen("its stride", sceGxmTextureGetStride(&tx));
    for (unsigned f : {0x85000000u, 0x86000000u, 0x87000000u}) { sceGxmTextureInitSwizzled(&tx, pixels, (SceGxmTextureFormat)f, 16, 16, 1); char n[32]; snprintf(n, sizeof n, "blocks, format %08x", f); seen(n, sample(6.5f / 16, 9.5f / 16)); }

    sceGxmTextureInitLinear(&tx, pixels, (SceGxmTextureFormat)F, 16, 8, 1); words("before setting anything"); seen("filtering unless asked", sample(4.f / 16, 2.5f / 8));
    sceGxmTextureSetMagFilter(&tx, SCE_GXM_TEXTURE_FILTER_LINEAR); sceGxmTextureSetMinFilter(&tx, SCE_GXM_TEXTURE_FILTER_LINEAR); words("both filters linear"); seen("half way between two", sample(4.f / 16, 2.5f / 8));
    sceGxmTextureSetMagFilter(&tx, SCE_GXM_TEXTURE_FILTER_POINT); sceGxmTextureSetMinFilter(&tx, SCE_GXM_TEXTURE_FILTER_POINT);
    for (int m = 0; m < 8; m++) { if (m == 4 || m == 5 || m == 6) continue; sceGxmTextureSetUAddrMode(&tx, (SceGxmTextureAddrMode)m); sceGxmTextureSetVAddrMode(&tx, (SceGxmTextureAddrMode)m); char n[64]; snprintf(n, sizeof n, "address mode %d, beyond the right", m); seen(n, sample(19.5f / 16, 2.5f / 8)); snprintf(n, sizeof n, "address mode %d, before the left", m); seen(n, sample(-3.5f / 16, 2.5f / 8)); }
    words("address mode 7");
    for (int m = 0; m < 8; m++) for (int k = 0; k < 2; k++) { k ? sceGxmTextureInitSwizzled(&tx, pixels, (SceGxmTextureFormat)F, 16, 8, 1) : sceGxmTextureInitTiled(&tx, pixels, (SceGxmTextureFormat)F, 16, 8, 1); sceGxmTextureSetMagFilter(&tx, SCE_GXM_TEXTURE_FILTER_POINT); sceGxmTextureSetMinFilter(&tx, SCE_GXM_TEXTURE_FILTER_POINT); int a = sceGxmTextureSetUAddrMode(&tx, (SceGxmTextureAddrMode)m); unsigned right = sample(19.5f / 16, 2.5f / 8), left = sample(-3.5f / 16, 2.5f / 8), edge = sample(16.2f / 16, 2.5f / 8); out("SEEN  mode %d, %s %08x  %08x %08x %08x", m, k ? "swizzled" : "tiled   ", a, right, left, edge); }
}
// Smoothed edges: several samples for each pixel, averaged at the end
static void smoothing() {
    for (int mode = 1; mode <= 2; mode++) {
        const int S = mode == 1 ? 2 : 4; SceGxmRenderTargetParams tp{}; tp.width = W; tp.height = H; tp.scenesPerFrame = 1; tp.multisampleMode = mode; tp.driverMemBlock = -1; SceGxmRenderTarget* rt = nullptr; char n[64];
        snprintf(n, sizeof n, "%d samples: a target", S); check(n, sceGxmCreateRenderTarget(&tp, &rt) == 0);
        SceGxmFragmentProgram* fp = nullptr; sceGxmShaderPatcherCreateFragmentProgram(patcher, id_of(color_f), SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4, (SceGxmMultisampleMode)mode, nullptr, (const SceGxmProgram*)color_v, &fp); snprintf(n, sizeof n, "%d samples: a program", S); check(n, fp != nullptr); if (!rt || !fp) continue;
        SceGxmDepthStencilSurface ds; sceGxmDepthStencilSurfaceInit(&ds, SCE_GXM_DEPTH_STENCIL_FORMAT_S8D24, SCE_GXM_DEPTH_STENCIL_SURFACE_TILED, mode == 2 ? W * 2 : W, gpu(W * H * 4 * S, 4096), nullptr);
        SceGxmColorSurface s; sceGxmColorSurfaceInit(&s, SCE_GXM_COLOR_FORMAT_U8U8U8U8_ABGR, SCE_GXM_COLOR_SURFACE_LINEAR, SCE_GXM_COLOR_SURFACE_SCALE_MSAA_DOWNSCALE, SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT, W, H, W, image);
        fill(0xFF000040); sceGxmBeginScene(ctx, 0, rt, nullptr, nullptr, nullptr, &s, &ds); shape(SCE_GXM_PRIMITIVE_TRIANGLES, {{-0.9f, -0.8f, 0xFF00FF00}, {0.8f, -0.7f, 0xFF00FF00}, {-0.6f, 0.9f, 0xFF00FF00}}, fp); end();
        int whole = 0, part = 0; unsigned sum = 0; for (int i = 0; i < W * H; i++) { unsigned g = image[i] >> 8 & 255; whole += g == 255; part += g && g != 255; sum += g; }
        snprintf(n, sizeof n, "%d samples: what was there before", S); seen(n, at(62, 2)); snprintf(n, sizeof n, "%d samples: inside", S); seen(n, at(20, 40)); snprintf(n, sizeof n, "%d samples: pixels in it whole", S); seen(n, whole); snprintf(n, sizeof n, "%d samples: pixels in its edges", S); seen(n, part); snprintf(n, sizeof n, "%d samples: pixels in all, by weight", S); seen(n, sum / 255);
        snprintf(n, sizeof n, "%d samples: an edge has shades", S); check(n, part > 40);
        // Where the samples are: a box whose edge moves across a pixel, an eighth at a time
        unsigned across = 0, down = 0; for (int k = 0; k < 8; k++) { float e = (32 + (k + 0.5f) / 8) / 32 - 1; for (int d = 0; d < 2; d++) { fill(0); sceGxmBeginScene(ctx, 0, rt, nullptr, nullptr, nullptr, &s, &ds); if (d) box(-1, -e, 1, 1, ~0u, fp); else box(-1, -1, e, 1, ~0u, fp); end(); unsigned v = ((at(32, 32) & 255) * S + 128) / 255; (d ? down : across) = (d ? down : across) << 4 | v; } }
        snprintf(n, sizeof n, "%d samples: covered, moving across", S); seen(n, across); snprintf(n, sizeof n, "%d samples: covered, moving down", S); seen(n, down);
    }
}
// Smaller copies of a texture. Every pixel's colour is how many words into the texture it is, so that shows where each copy's kept.
static void quad(int w, int h, float u0 = 0) {
    fill(0); auto* p = (TextureVertex*)gpu(4 * sizeof(TextureVertex)); float x = w / 32.f - 1, y = 1 - h / 32.f; const TextureVertex t[4] = {{-1, 1, u0, 0, 1, 1, 1, 1}, {x, 1, u0 + 1, 0, 1, 1, 1, 1}, {-1, y, u0, 1, 1, 1, 1, 1}, {x, y, u0 + 1, 1, 1, 1, 1, 1}}; memcpy(p, t, sizeof t);
    begin(); use(texture_vp, texture_fp, texture_v); sceGxmSetFragmentTexture(ctx, 0, &tx); sceGxmSetVertexStream(ctx, 0, p); sceGxmDraw(ctx, SCE_GXM_PRIMITIVE_TRIANGLE_STRIP, SCE_GXM_INDEX_FORMAT_U16, indices, 4); end();
}
static void mipmaps() {
    unsigned* m = (unsigned*)gpu(0x20000, 4096); texels = (unsigned char*)m; for (int i = 0; i < 0x8000; i++) m[i] = 0xFF000000 | i; const SceGxmTextureFormat F = SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR; char n[64];
    const struct { const char* n; int (*init)(SceGxmTexture*, const void*, SceGxmTextureFormat, unsigned, unsigned, unsigned); int w, h; } kinds[] = {{"rows, 64 x 64", sceGxmTextureInitLinear, 64, 64}, {"rows, 48 x 24", sceGxmTextureInitLinear, 48, 24}, {"swizzled, 32 x 32", sceGxmTextureInitSwizzled, 32, 32}, {"swizzled, 33 x 20", sceGxmTextureInitSwizzledArbitrary, 33, 20}, {"tiled, 64 x 64", sceGxmTextureInitTiled, 64, 64}};
    auto plain = [] { sceGxmTextureSetMinFilter(&tx, SCE_GXM_TEXTURE_FILTER_POINT); sceGxmTextureSetMagFilter(&tx, SCE_GXM_TEXTURE_FILTER_POINT); sceGxmTextureSetMipFilter(&tx, SCE_GXM_TEXTURE_MIP_FILTER_DISABLED); };
    for (auto& k : kinds) { if (int bad = k.init(&tx, m, F, k.w, k.h, 4)) { seen(k.n, bad); continue; } plain(); for (int l = 0; l < 4; l++) { int w = k.w >> l, h = k.h >> l; quad(w, h); snprintf(n, sizeof n, "copy %d, %s", l, k.n); out("SEEN  %-32s first %6x right %6x below %6x", n, at(0, 0) & 0xFFFFFF, at(1, 0) & 0xFFFFFF, at(0, 1) & 0xFFFFFF); } }
    sceGxmTextureInitSwizzled(&tx, m, F, 32, 32, 4); words("4 copies"); sceGxmTextureInitSwizzled(&tx, m, F, 32, 32, 0); words("asked for 0 copies"); plain(); quad(16, 16); seen("asked for 0 copies, at half size", at(0, 0));
    for (int f = 0; f < 4; f++) for (int b = 0; b < 2; b++) { sceGxmTextureInitSwizzled(&tx, m, F, 32, 32, 4); plain(); sceGxmTextureSetMinFilter(&tx, (SceGxmTextureFilter)f); sceGxmTextureSetMipFilter(&tx, b ? SCE_GXM_TEXTURE_MIP_FILTER_ENABLED : SCE_GXM_TEXTURE_MIP_FILTER_DISABLED); quad(16, 16); snprintf(n, sizeof n, "half size, filter %d, between copies %d", f, b); seen(n, at(3, 3)); }
    for (int w : {31, 27, 24, 23, 22, 20, 17}) { sceGxmTextureInitSwizzled(&tx, m, F, 32, 32, 4); plain(); quad(w, w); snprintf(n, sizeof n, "32 drawn as %d: which copy?", w); seen(n, (at(0, 0) & 0xFFFFFF) >= 1024); }
    for (int b : {0, 15, 27, 31, 34, 35, 36, 39, 43, 47, 63}) { sceGxmTextureInitSwizzled(&tx, m, F, 32, 32, 4); plain(); sceGxmTextureSetLodBias(&tx, b); quad(32, 32); unsigned v = at(0, 0) & 0xFFFFFF; snprintf(n, sizeof n, "same size, bias %d: which copy?", b); seen(n, v >= 1344 ? 3 : v >= 1280 ? 2 : v >= 1024); }
}
// Pictures that hold more than 0 to 1, in more steps than 255: what bright lights and glows are made with
static void wide() {
    unsigned* big = nullptr; static SceGxmColorSurface s; char n[64];
    // The program's answer has to be of the sort that the picture's kept as, or nothing's drawn. The chip remembers what was there, so each has a fresh place.
    constexpr auto four = SCE_GXM_OUTPUT_REGISTER_FORMAT_HALF4, two = SCE_GXM_OUTPUT_REGISTER_FORMAT_HALF2, f1 = SCE_GXM_OUTPUT_REGISTER_FORMAT_FLOAT, f2 = SCE_GXM_OUTPUT_REGISTER_FORMAT_FLOAT2, s2 = SCE_GXM_OUTPUT_REGISTER_FORMAT_SHORT2, u2 = SCE_GXM_OUTPUT_REGISTER_FORMAT_USHORT2, c4 = SCE_GXM_OUTPUT_REGISTER_FORMAT_CHAR4, b4 = SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4;
    auto program = [&](const unsigned char* g, const unsigned char* v, const SceGxmBlendInfo* b, SceGxmOutputRegisterFormat o) { SceGxmFragmentProgram* f = nullptr; trouble("no program with this sort of answer", sceGxmShaderPatcherCreateFragmentProgram(patcher, id_of(g), o, SCE_GXM_MULTISAMPLE_NONE, b, (const SceGxmProgram*)v, &f)); return f; };
    SceGxmBlendInfo add{}; add.colorMask = SCE_GXM_COLOR_MASK_ALL; add.colorFunc = add.alphaFunc = SCE_GXM_BLEND_FUNC_ADD; add.colorSrc = add.alphaSrc = add.colorDst = add.alphaDst = SCE_GXM_BLEND_FACTOR_ONE;
    auto *plain = program(clear_f, clear_v, nullptr, four), *more = program(clear_f, clear_v, &add, four); if (!plain || !more) return;
    SceGxmFragmentProgram* other = nullptr; bool wide_out = true; auto draw = [&](unsigned format, bool first, float r, float g, float b, float a) {
        sceGxmColorSurfaceInit(&s, (SceGxmColorFormat)format, SCE_GXM_COLOR_SURFACE_LINEAR, SCE_GXM_COLOR_SURFACE_SCALE_NONE, wide_out ? SCE_GXM_OUTPUT_REGISTER_SIZE_64BIT : SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT, W, H, W, big); if (int bad = sceGxmBeginScene(ctx, 0, target, nullptr, nullptr, nullptr, &s, &depth)) { seen("no scene", bad); return; }
        auto* was = clear_fp; clear_fp = other ? other : first ? plain : more; clear(r, g, b, a); clear_fp = was; end(); };
    const struct { const char* n; unsigned f; SceGxmOutputRegisterFormat o; } fm[] = {{"F16 R", SCE_GXM_COLOR_FORMAT_F16_R, two}, {"F16 G", SCE_GXM_COLOR_FORMAT_F16_G, two}, {"F16F16 GR", SCE_GXM_COLOR_FORMAT_F16F16_GR, two}, {"F16F16 RG", SCE_GXM_COLOR_FORMAT_F16F16_RG, two}, {"F32 R", SCE_GXM_COLOR_FORMAT_F32_R, f1}, {"S16 R", SCE_GXM_COLOR_FORMAT_S16_R, s2}, {"S16S16 GR", SCE_GXM_COLOR_FORMAT_S16S16_GR, s2}, {"U16 R", SCE_GXM_COLOR_FORMAT_U16_R, u2}, {"U16U16 GR", SCE_GXM_COLOR_FORMAT_U16U16_GR, u2},
        {"U2U10U10U10 ABGR", SCE_GXM_COLOR_FORMAT_U2U10U10U10_ABGR, four}, {"U10U10U10U2 RGBA", SCE_GXM_COLOR_FORMAT_U10U10U10U2_RGBA, four}, {"S8 R", SCE_GXM_COLOR_FORMAT_S8_R, c4}, {"U8U8 GR", SCE_GXM_COLOR_FORMAT_U8U8_GR, b4}, {"U8U8 RA", SCE_GXM_COLOR_FORMAT_U8U8_RA, b4}, {"S8S8S8S8 ABGR", SCE_GXM_COLOR_FORMAT_S8S8S8S8_ABGR, c4},
        {"F16F16F16F16 ABGR", SCE_GXM_COLOR_FORMAT_F16F16F16F16_ABGR, four}, {"F16F16F16F16 ARGB", SCE_GXM_COLOR_FORMAT_F16F16F16F16_ARGB, four}, {"F16F16F16F16 RGBA", SCE_GXM_COLOR_FORMAT_F16F16F16F16_RGBA, four}, {"F16F16F16F16 BGRA", SCE_GXM_COLOR_FORMAT_F16F16F16F16_BGRA, four}, {"F32F32 GR", SCE_GXM_COLOR_FORMAT_F32F32_GR, f2}, {"F10F11F11 BGR", SCE_GXM_COLOR_FORMAT_F10F11F11_BGR, four}, {"F11F11F10 RGB", SCE_GXM_COLOR_FORMAT_F11F11F10_RGB, four}, {"SE5M9M9M9 BGR", SCE_GXM_COLOR_FORMAT_SE5M9M9M9_BGR, four}, {"U2F10F10F10 ABGR", SCE_GXM_COLOR_FORMAT_U2F10F10F10_ABGR, four}};
    for (auto& t : fm) { big = (unsigned*)gpu(W * H * 8, 4096); memset(big, 0, W * H * 8); other = nullptr; wide_out = t.o == four || t.o == f2; if (t.o != four && !(other = program(clear_f, clear_v, nullptr, t.o))) continue; draw(t.f, true, 3, -0.75f, 0.3f, 0.6f); snprintf(n, sizeof n, "3 -.75 .3 .6 as %s", t.n); seen(n, big[0]); snprintf(n, sizeof n, "... the next word"); seen(n, big[1]); }
    other = nullptr; wide_out = true; big = (unsigned*)gpu(W * H * 8, 4096); const unsigned F = SCE_GXM_COLOR_FORMAT_F16F16F16F16_ABGR; draw(F, true, 3, 0.5f, -2, 1); draw(F, false, 4, 0.25f, 1, 1); seen("two lights added, as floats: green, red", big[0]); seen("... alpha, blue", big[1]);
    // Bigger than 1 is kept in between, so a quarter of it isn't a quarter of 1
    big = (unsigned*)gpu(W * H * 8, 4096); sceGxmTextureInitLinear(&tx, big, SCE_GXM_TEXTURE_FORMAT_F16F16F16F16_ABGR, W, H, 1); sceGxmTextureSetMagFilter(&tx, SCE_GXM_TEXTURE_FILTER_LINEAR); draw(F, true, 3, 0.5f, 8, 2);
    fill(0); auto* p = (TextureVertex*)gpu(4 * sizeof(TextureVertex)); const TextureVertex t[4] = {{-1, 1, .4f, .4f, .25f, .25f, .0625f, .25f}, {1, 1, .4f, .4f, .25f, .25f, .0625f, .25f}, {-1, -1, .4f, .4f, .25f, .25f, .0625f, .25f}, {1, -1, .4f, .4f, .25f, .25f, .0625f, .25f}}; memcpy(p, t, sizeof t);
    begin(); use(texture_vp, texture_fp, texture_v); sceGxmSetFragmentTexture(ctx, 0, &tx); sceGxmSetVertexStream(ctx, 0, p); sceGxmDraw(ctx, SCE_GXM_PRIMITIVE_TRIANGLE_STRIP, SCE_GXM_INDEX_FORMAT_U16, indices, 4); end(); seen("3 .5 8 2 read back, a quarter of it", at(32, 32));
}
// Bones: matrices that the shader reads out of memory for itself
static void bones() {
    struct Vertex { float p[3], n[3], uv[2]; unsigned char bone[4]; float weight[4]; }; SceGxmVertexAttribute a[5] = {{0, 0, SCE_GXM_ATTRIBUTE_FORMAT_F32, 3, (unsigned short)reg(skinned_lit_v, "a_pos")}, {0, 12, SCE_GXM_ATTRIBUTE_FORMAT_F32, 3, (unsigned short)reg(skinned_lit_v, "a_nrm")}, {0, 24, SCE_GXM_ATTRIBUTE_FORMAT_F32, 2, (unsigned short)reg(skinned_lit_v, "a_uv")}, {0, 32, SCE_GXM_ATTRIBUTE_FORMAT_U8, 4, (unsigned short)reg(skinned_lit_v, "a_bones")}, {0, 36, SCE_GXM_ATTRIBUTE_FORMAT_F32, 4, (unsigned short)reg(skinned_lit_v, "a_weights")}};
    SceGxmVertexStream s = {sizeof(Vertex), SCE_GXM_INDEX_SOURCE_INDEX_16BIT}; SceGxmVertexProgram* vp = nullptr; trouble("no vertex program: vp", sceGxmShaderPatcherCreateVertexProgram(patcher, id_of(skinned_lit_v), a, 5, &s, 1, &vp)); SceGxmFragmentProgram* fp = fragment(clear_f, skinned_lit_v, 0, 99, 0, 0); check("a program with bones", vp && fp); if (!vp || !fp) return;
    float* m = (float*)gpu(2048, 256); for (int i = 0; i < 32; i++) { memcpy(m + i * 16, identity, 64); m[i * 16 + 12] = i * 0.0625f; } // bone n moves things n * 2 pixels right
    auto* v = (Vertex*)gpu(4 * sizeof(Vertex)); for (int i = 0; i < 4; i++) v[i] = {{i & 1 ? -0.5f : -1.f, i & 2 ? -0.5f : 0.5f, 0.5f}, {0, 0, 1}, {0, 0}, {16, 8, 31, 0}, {0.5f, 0.5f, 0, 0}};
    fill(0); begin(); sceGxmSetVertexProgram(ctx, vp); sceGxmSetFragmentProgram(ctx, fp); void* u; sceGxmReserveVertexDefaultUniformBuffer(ctx, &u); for (const char* k : {"u_mvp", "u_model"}) sceGxmSetUniformDataF(u, sceGxmProgramFindParameterByName((const SceGxmProgram*)skinned_lit_v, k), 0, 16, identity);
    sceGxmReserveFragmentDefaultUniformBuffer(ctx, &u); const float c[4] = {1, 1, 0, 1}; sceGxmSetUniformDataF(u, sceGxmProgramFindParameterByName((const SceGxmProgram*)clear_f, "uClearColor"), 0, 4, c);
    sceGxmSetVertexUniformBuffer(ctx, 0, m); sceGxmSetVertexStream(ctx, 0, v); sceGxmDraw(ctx, SCE_GXM_PRIMITIVE_TRIANGLE_STRIP, SCE_GXM_INDEX_FORMAT_U16, indices, 4); end();
    int first = -1, last = -1; for (int x = 0; x < W; x++) if (at(x, 32)) { if (first < 0) first = x; last = x; } seen("half bone 16, half bone 8: from", first); seen("to", last); check("moved by both bones", first == 24 && last == 39);
}
static void queue() {
    unsigned d = 0x1234; int r = sceGxmDisplayQueueAddEntry(sync_a, sync_b, &d); d = 0x5678; r |= sceGxmDisplayQueueAddEntry(sync_b, sync_a, &d); check("display queue takes two", r == 0);
    sceGxmDisplayQueueFinish(); check("both were shown, in order", flips == 2 && flip_data == 0x5678);
    unsigned long long t = sceKernelGetProcessTimeWide(); for (int i = 0; i < 12; i++) sceGxmDisplayQueueAddEntry(i & 1 ? sync_b : sync_a, i & 1 ? sync_a : sync_b, &d); sceGxmDisplayQueueFinish(); t = sceKernelGetProcessTimeWide() - t; check("twelve frames take twelve frames", t > 180000 && t < 220000);
}
// ---- Other new things: pipes, small heaps, sockets
static int pipe_id;
static int pipe_reader(SceSize, void*) { char b[8] = {}; unsigned got = 0, us = 1000000; int r = sceKernelReceiveMsgPipe(pipe_id, b, 5, 1, &got, &us); return r ? r : (int)(got << 8 | (unsigned char)b[0]); }
static void others() {
    pipe_id = sceKernelCreateMsgPipe("pipe", 0x40, 0xC, 4096, nullptr); check("a message pipe", pipe_id > 0);
    unsigned done = 0; seen("send 3, mode 1", sceKernelSendMsgPipe(pipe_id, (void*)"abc", 3, 1, &done, nullptr)); seen("  sent", done);
    char b[8] = {}; done = 0; unsigned us = 1000; seen("ask for 5, mode 1", sceKernelReceiveMsgPipe(pipe_id, b, 5, 1, &done, &us)); seen("  got", done);
    us = 1000; seen("empty, for a millisecond", sceKernelReceiveMsgPipe(pipe_id, b, 5, 1, &done, &us)); seen("empty, without waiting", sceKernelTryReceiveMsgPipe(pipe_id, b, 5, 1, &done));
    int t = sceKernelCreateThread("reader", pipe_reader, 0x10000100, 0x4000, 0, 0, nullptr), st = 0; sceKernelStartThread(t, 0, nullptr); sceKernelDelayThread(2000); sceKernelSendMsgPipe(pipe_id, (void*)"xyz", 3, 1, &done, nullptr); sceKernelWaitThreadEnd(t, &st, nullptr); sceKernelDeleteThread(t); seen("a reader that waited", st);
    // What the modes mean: ask for more than there is, each way
    for (int mode : {0, 1, 4, 5, 0x10, 0x11, 0x14}) { sceKernelTryReceiveMsgPipe(pipe_id, b, 8, 0, &done); sceKernelSendMsgPipe(pipe_id, (void*)"abc", 3, 0, &done, nullptr); us = 1000; done = 0x77; int r = sceKernelReceiveMsgPipe(pipe_id, b, 5, mode, &done, &us); int left = 0; SceKernelMppInfo mi{}; mi.size = sizeof mi; sceKernelGetMsgPipeInfo(pipe_id, &mi); left = mi.freeSize; out("SEEN  %-26s %08x got %d free %d", (std::string("ask for 5 of 3, mode ") + std::to_string(mode)).c_str(), r, done, left); while (sceKernelTryReceiveMsgPipe(pipe_id, b, 1, 0, &done) == 0 && done == 1) {} }
    sceKernelDeleteMsgPipe(pipe_id);
    int s = sceKernelCreateSema("sema", 0, 2, 5, nullptr); sceKernelPollSema(s, 1); SceKernelSemaInfo si{}; si.size = sizeof si; int r = sceKernelGetSemaInfo(s, &si); check("sceKernelGetSemaInfo", !r && si.initCount == 2 && si.currentCount == 1 && si.maxCount == 5 && !strcmp(si.name, "sema")); sceKernelDeleteSema(s);
    void* m = malloc(0x10000); SceClibMspace sp = sceClibMspaceCreate(m, 0x10000); void* x = sceClibMspaceMalloc(sp, 1000), *y = sceClibMspaceMemalign(sp, 256, 500); check("a small heap", x && y && !((uintptr_t)y & 255) && !sceClibMspaceMalloc(sp, 0x20000)); sceClibMspaceFree(sp, x); sceClibMspaceFree(sp, y); check("a small heap, emptied", sceClibMspaceIsHeapEmpty(sp)); sceClibMspaceDestroy(sp); free(m);

}
static void network() {
    sceSysmoduleLoadModule(SCE_SYSMODULE_NET); static char mem[0x40000]; SceNetInitParam np{mem, sizeof mem, 0}; int r = sceNetInit(&np); seen("sceNetInit", r); if (r < 0) return; seen("sceNetCtlInit", sceNetCtlInit()); int state = -1; sceNetCtlInetGetState(&state); seen("connected?", state);
    char b[8] = {}; unsigned size; auto address = [](unsigned short port) { SceNetSockaddrIn a{}; a.sin_len = sizeof a; a.sin_family = SCE_NET_AF_INET; a.sin_port = sceNetHtons(port); sceNetInetPton(SCE_NET_AF_INET, "127.0.0.1", &a.sin_addr); return a; };
    auto A = address(41000), B = address(0); SceNetSockaddr* pa = (SceNetSockaddr*)&A; int one = 1, soon = 2000000; auto quick = [&](int s) { sceNetSetsockopt(s, SCE_NET_SOL_SOCKET, SCE_NET_SO_RCVTIMEO, &soon, 4); sceNetSetsockopt(s, SCE_NET_SOL_SOCKET, SCE_NET_SO_SNDTIMEO, &soon, 4); };
    int u = sceNetSocket("u", SCE_NET_AF_INET, SCE_NET_SOCK_DGRAM, 0), v = sceNetSocket("v", SCE_NET_AF_INET, SCE_NET_SOCK_DGRAM, 0); check("two datagram sockets", u >= 0 && v >= 0); if (u < 0 || v < 0) return; quick(u);
    seen("bind", sceNetBind(u, pa, sizeof A)); seen("send 5 to ourselves", sceNetSendto(v, "hello", 5, 0, pa, sizeof A)); size = sizeof B; seen("receive them", sceNetRecvfrom(u, b, 8, 0, (SceNetSockaddr*)&B, &size)); seen("the first letter", b[0]);
    sceNetSetsockopt(u, SCE_NET_SOL_SOCKET, SCE_NET_SO_NBIO, &one, 4); seen("nothing to read", sceNetRecv(u, b, 8, 0)); sceNetSocketClose(u); sceNetSocketClose(v);
    int l = sceNetSocket("l", SCE_NET_AF_INET, SCE_NET_SOCK_STREAM, 0), c = sceNetSocket("c", SCE_NET_AF_INET, SCE_NET_SOCK_STREAM, 0), on = -1; sceNetSetsockopt(l, SCE_NET_SOL_SOCKET, SCE_NET_SO_REUSEADDR, &one, 4); quick(l); quick(c);
    seen("bind", sceNetBind(l, pa, sizeof A)); seen("listen", r = sceNetListen(l, 1)); if (r >= 0) seen("connect", r = sceNetConnect(c, pa, sizeof A));
    if (r >= 0) { size = sizeof B; on = sceNetAccept(l, (SceNetSockaddr*)&B, &size); check("accept", on >= 0); }
    if (on >= 0) {
        int ep = sceNetEpollCreate("e", 0); SceNetEpollEvent ev{}; ev.events = SCE_NET_EPOLLIN; ev.data.u32 = 77; seen("watch it", sceNetEpollControl(ep, SCE_NET_EPOLL_CTL_ADD, on, &ev)); SceNetEpollEvent got{}; seen("quiet", sceNetEpollWait(ep, &got, 1, 10000));
        sceNetSend(c, "over", 4, 0); seen("speaking", sceNetEpollWait(ep, &got, 1, 1000000)); quick(on); seen("receive 4", sceNetRecv(on, b, 8, 0)); sceNetSocketClose(c); c = -1; seen("closed", sceNetRecv(on, b, 8, 0)); sceNetSocketClose(on); sceNetEpollDestroy(ep); }
    if (c >= 0) sceNetSocketClose(c);
    sceNetSocketClose(l); sceNetCtlTerm(); sceNetTerm();
}
static void frame() { // the system draws its boxes over whatever this names
    SceCommonDialogUpdateParam u{}; u.renderTarget.colorFormat = SCE_GXM_COLOR_FORMAT_A8B8G8R8; u.renderTarget.surfaceType = SCE_GXM_COLOR_SURFACE_LINEAR; u.renderTarget.width = 960; u.renderTarget.height = 544; u.renderTarget.strideInPixels = 960; u.renderTarget.colorSurfaceData = fb; u.displaySyncObject = sync_a;
    sceCommonDialogUpdate(&u); sceDisplayWaitVblankStart();
}
static void dialogs() {
    sceGxmMapMemory(fb, 0x200000, SCE_GXM_MEMORY_ATTRIB_RW); static SceCommonDialogConfigParam cc; sceCommonDialogConfigParamInit(&cc); sceCommonDialogSetConfigParam(&cc);
    SceMsgDialogParam p; sceMsgDialogParamInit(&p); SceMsgDialogUserMessageParam um{}; um.buttonType = SCE_MSG_DIALOG_BUTTON_TYPE_YESNO; um.msg = (const SceChar8*)"Please choose No."; p.mode = SCE_MSG_DIALOG_MODE_USER_MSG; p.userMsgParam = &um;
    patient = true; check("a message box", sceMsgDialogInit(&p) == 0); while (sceMsgDialogGetStatus() == SCE_COMMON_DIALOG_STATUS_RUNNING) frame();
    SceMsgDialogResult mr{}; sceMsgDialogGetResult(&mr); check("the answer was No", mr.buttonId == SCE_MSG_DIALOG_BUTTON_ID_NO); sceMsgDialogTerm();
    static SceWChar16 title[32], first[32], typed[33]; const char *t = "Type: Vita", *f = "Vit"; for (int i = 0; t[i]; i++) title[i] = t[i]; for (int i = 0; f[i]; i++) first[i] = f[i];
    SceImeDialogParam ip; sceImeDialogParamInit(&ip); ip.supportedLanguages = 0x0001FFFF; ip.languagesForced = SCE_TRUE; ip.title = title; ip.maxTextLength = 32; ip.initialText = first; ip.inputTextBuffer = typed; check("the keyboard", sceImeDialogInit(&ip) == 0);
    while (sceImeDialogGetStatus() == SCE_COMMON_DIALOG_STATUS_RUNNING) frame();
    SceImeDialogResult ir{}; sceImeDialogGetResult(&ir); check("Vita was typed", ir.button == SCE_IME_DIALOG_BUTTON_ENTER && typed[0] == 'V' && typed[3] == 'a' && !typed[4]); sceImeDialogTerm();
}
int main() {
    sceIoMkdir("ux0:data/vitamink-graphics", 0777); keep("", true); screen_open(); out("The drawing is done out of sight: these lines are what it found."); int w = sceKernelCreateThread("watch", watch, 0x10000100, 0x4000, 0, 0, nullptr); sceKernelStartThread(w, 0, nullptr);
    start(); if (clear_vp && clear_fp && color_vp && color_fp && texture_vp && texture_fp) { drawing(); textures(); bones(); smoothing(); mipmaps(); wide(); queue(); } others(); dialogs(); patient = false; network(); patient = true;
    out("%d passed, %d failed", passed, failed); out("Saved to ux0:data/vitamink-graphics/results.txt"); out("Press Start to finish.");
    for (SceCtrlData c{}; !(c.buttons & SCE_CTRL_START);) { sceCtrlReadBufferPositive(0, &c, 1); sceDisplayWaitVblankStart(); }
    sceKernelExitProcess(0);
}
