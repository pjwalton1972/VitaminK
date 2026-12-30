// SPDX-License-Identifier: GPL-3.0-or-later
// Has Sony's shader compiler, on a real Vita, compile the small shaders in cases.h; draws with each; and keeps the compiled
// shaders and the pictures, all in one file: ux0:data/vitamink-shaders/results.bin. Given that file without its pictures,
// VitaminK draws them itself, and compare.py says where the two differ.
// If one of them hangs the graphics chip, starting again goes on from the next.
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <map>
#include <string>
#include <vector>
#include <malloc.h>
#include <psp2/ctrl.h>
#include <psp2/gxm.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/clib.h>
#include <psp2/kernel/modulemgr.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/shacccg.h>
#include "screen.h"
#include "cases.h"

extern "C" { int _newlib_heap_size_user = 96 << 20; }
#define DIR "ux0:data/vitamink-shaders"
static volatile unsigned lines; static volatile bool patient;
static void append(const char* file, const void* p, unsigned n) { int f = sceIoOpen(file, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_APPEND, 0777); if (f >= 0) { sceIoWrite(f, p, n); sceIoClose(f); } }
static void out(const char* f, ...) { char b[256]; va_list a; va_start(a, f); vsnprintf(b, sizeof b - 1, f, a); va_end(a); screen_line(b); sceClibPrintf("%s\n", b); strcat(b, "\n"); append(DIR "/results.txt", b, strlen(b)); lines = lines + 1; }
static int watch(SceSize, void*) {
    unsigned last = lines; for (int quiet = 0;; quiet++) { sceKernelDelayThread(1000000); if (last != lines || patient) { last = lines; quiet = 0; } if (quiet == 30) { out("STUCK: start this again, and it'll go on from the next one"); sceKernelDelayThread(3000000); sceKernelExitProcess(0); } }
}

// ---- The file: records, one after another
enum Kind : unsigned { Shader, Problem, Compiled, Trying, Picture }; // Compiled: every shader's there
struct Record { char name[40]; unsigned kind, size; };
static std::map<std::string, std::vector<unsigned char>> shaders; static std::map<std::string, bool> drawn, refused;
static void keep(Kind k, const std::string& name, const void* p = nullptr, unsigned n = 0) {
    std::vector<unsigned char> b(sizeof(Record) + ((n + 3) & ~3u)); Record r{}; strncpy(r.name, name.c_str(), 39); r.kind = k; r.size = n; memcpy(b.data(), &r, sizeof r); if (n) memcpy(b.data() + sizeof r, p, n); append(DIR "/results.bin", b.data(), b.size());
}
static void look_back() { // at what an earlier run got done
    int f = sceIoOpen(DIR "/results.bin", SCE_O_RDONLY, 0); if (f < 0) return;
    for (Record r; sceIoRead(f, &r, sizeof r) == (int)sizeof r;) {
        r.name[39] = 0; if (r.size > 1 << 20) break;
        std::vector<unsigned char> d((r.size + 3) & ~3u); if (sceIoRead(f, d.data(), d.size()) != (int)d.size()) break;
        if (r.kind == Shader) shaders[r.name] = d; else if (r.kind == Problem) refused[r.name] = true; else if (r.kind == Trying || r.kind == Picture) drawn[r.name] = true;
    }
    sceIoClose(f);
}

// ---- Compiling
static const char* source; static SceShaccCgSourceFile file;
static SceShaccCgSourceFile* open_source(const char*, const SceShaccCgSourceLocation*, const SceShaccCgCompileOptions*, const char**) { file = {"shader.cg", source, (SceUInt32)strlen(source)}; return &file; }
static const char DEFAULT_V[] = V(""), DEFAULT_F[] = "float4 main(float4 t : TEXCOORD0) : COLOR { return t; }";
static bool compile(const std::string& name, const char* text, bool vertex, bool fast) {
    if (shaders.count(name) || refused.count(name)) return true; // by an earlier run
    SceShaccCgCompileOptions o; sceShaccCgInitializeCompileOptions(&o); o.mainSourceFile = "shader.cg"; o.targetProfile = vertex ? SCE_SHACCCG_PROFILE_VP : SCE_SHACCCG_PROFILE_FP; o.entryFunctionName = "main";
    if (fast) { o.optimizationLevel = 3; o.useFastmath = 1; o.useFastprecision = 1; o.useFastint = 1; } else { o.optimizationLevel = 1; o.useFastmath = 0; o.useFastprecision = 0; o.useFastint = 0; }
    o.useFx = 1; o.warningLevel = 0; SceShaccCgCallbackList cb; sceShaccCgInitializeCallbackList(&cb, SCE_SHACCCG_TRIVIAL); cb.openFile = open_source; source = text;
    auto* r = sceShaccCgCompileProgram(&o, &cb, 0); bool ok = r && r->programData && r->programSize; std::string said;
    if (r) for (int i = 0; i < r->diagnosticCount; i++) if (r->diagnostics[i].level == SCE_SHACCCG_DIAGNOSTIC_LEVEL_ERROR || !ok) { said += r->diagnostics[i].message; said += "\n"; }
    if (ok) { keep(Shader, name, r->programData, r->programSize); shaders[name].assign(r->programData, r->programData + ((r->programSize + 3) & ~3u)); }
    else { if (said.empty()) said = "nothing came back"; keep(Problem, name, said.data(), said.size()); out("FAIL  %s: %.150s", name.c_str(), said.c_str()); }
    if (r) sceShaccCgDestroyCompileOutput(r);
    return ok;
}
static void* get(unsigned n) { return malloc(n); }
static int compile_all(SceSize, void*) {
    int n = 0; const int all = sizeof CASES / sizeof *CASES;
    for (int fast = 0; fast < 2; fast++) {
        const std::string end = fast ? ".fast" : ".plain"; compile("default.v" + end, DEFAULT_V, true, fast); compile("default.f" + end, DEFAULT_F, false, fast);
        for (auto& c : CASES) { if (c.f) compile(std::string(c.name) + ".f" + end, c.f, false, fast); if (c.v) compile(std::string(c.name) + ".v" + end, c.v, true, fast); lines = lines + 1; if (++n % 20 == 0) out("Compiled %d of %d", n, all * 2); }
    }
    keep(Compiled, "all"); return 0;
}
static bool all_there() {
    for (std::string end : {".plain", ".fast"}) for (auto& c : CASES) for (auto& n : {c.f ? c.name + (".f" + end) : "default.f" + end, c.v ? c.name + (".v" + end) : "default.v" + end}) if (!shaders.count(n) && !refused.count(n)) return false;
    return true;
}
static bool find_compiler() {
    static const char* const places[] = {"ur0:data/libshacccg.suprx", "ur0:data/external/libshacccg.suprx", "ux0:data/libshacccg.suprx", "ux0:data/external/libshacccg.suprx", DIR "/libshacccg.suprx"}; int r = 0;
    for (auto p : places) { SceIoStat s; if (sceIoGetstat(p, &s) < 0) continue; int status = 0; r = sceKernelLoadStartModule(p, 0, nullptr, 0, nullptr, &status); out("SEEN  %s: %08x", p, r); if (r >= 0) { sceShaccCgSetDefaultAllocator(get, free); const char* v = sceShaccCgGetVersionString(); out("SEEN  the compiler: %s", v ? v : "?"); return true; } }
    out("FAIL  Sony's shader compiler isn't here: ur0:data/libshacccg.suprx"); return false;
}

// ---- Drawing
constexpr int W = 16, H = 16;
static SceGxmContext* ctx; static SceGxmShaderPatcher* patcher; static SceGxmRenderTarget* target; static SceGxmDepthStencilSurface depth; static SceGxmTexture tex, box, near; static SceGxmColorSurface surface;
constexpr int PLACES = 64; static unsigned *image, *pictures; // each picture has a fresh place, as the chip remembers what used to be there
static unsigned char* pool; static unsigned pool_at; static unsigned short* indices; static float* vertices; static float* buffer;
static void* gpu(unsigned size, unsigned align = 64) { pool_at = (pool_at + align - 1) & ~(align - 1); void* p = pool + pool_at; pool_at += size; return p; }
static void* block(unsigned type, unsigned size) { void* p = nullptr; int b = sceKernelAllocMemBlock("shadertest", type, size, nullptr); sceKernelGetMemBlockBase(b, &p); return p; }
static bool ok(const char* what, int r) { if (r) out("FAIL  %s: %08x", what, r); return !r; }
static unsigned swizzled(unsigned x, unsigned y) { unsigned r = 0; for (int i = 0; i < 8; i++) r |= (y >> i & 1) << (2 * i) | (x >> i & 1) << (2 * i + 1); return r; }
static float list[32], matrix[16] = {.8f, .3f, .1f, .5f, -.2f, .9f, .4f, .3f, .2f, -.1f, .7f, .2f, .1f, .2f, .3f, 1};
static bool start() {
    SceGxmInitializeParams ip{}; ip.displayQueueMaxPendingCount = 1; ip.parameterBufferSize = SCE_GXM_DEFAULT_PARAMETER_BUFFER_SIZE; ip.displayQueueCallback = [](const void*) {}; ip.displayQueueCallbackDataSize = 4; if (!ok("sceGxmInitialize", sceGxmInitialize(&ip))) return false;
    pool = (unsigned char*)block(SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW, 0x100000); sceGxmMapMemory(pool, 0x100000, SCE_GXM_MEMORY_ATTRIB_RW);
    SceGxmContextParams cp{}; cp.hostMem = malloc(SCE_GXM_MINIMUM_CONTEXT_HOST_MEM_SIZE); cp.hostMemSize = SCE_GXM_MINIMUM_CONTEXT_HOST_MEM_SIZE;
    auto ring = [](void*& p, SceSize& n, unsigned size) { p = block(SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, size); n = size; sceGxmMapMemory(p, size, SCE_GXM_MEMORY_ATTRIB_READ); };
    ring(cp.vdmRingBufferMem, cp.vdmRingBufferMemSize, SCE_GXM_DEFAULT_VDM_RING_BUFFER_SIZE); ring(cp.vertexRingBufferMem, cp.vertexRingBufferMemSize, SCE_GXM_DEFAULT_VERTEX_RING_BUFFER_SIZE); ring(cp.fragmentRingBufferMem, cp.fragmentRingBufferMemSize, SCE_GXM_DEFAULT_FRAGMENT_RING_BUFFER_SIZE);
    cp.fragmentUsseRingBufferMem = block(SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, SCE_GXM_DEFAULT_FRAGMENT_USSE_RING_BUFFER_SIZE); cp.fragmentUsseRingBufferMemSize = SCE_GXM_DEFAULT_FRAGMENT_USSE_RING_BUFFER_SIZE;
    sceGxmMapFragmentUsseMemory(cp.fragmentUsseRingBufferMem, cp.fragmentUsseRingBufferMemSize, &cp.fragmentUsseRingBufferOffset); if (!ok("sceGxmCreateContext", sceGxmCreateContext(&cp, &ctx))) return false;
    constexpr unsigned ROOM = 0x40000; SceGxmShaderPatcherParams pp{}; pp.hostAllocCallback = [](void*, unsigned n) { return malloc(n); }; pp.hostFreeCallback = [](void*, void* p) { free(p); }; pp.bufferMem = block(SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, ROOM); pp.bufferMemSize = ROOM; sceGxmMapMemory(pp.bufferMem, ROOM, SCE_GXM_MEMORY_ATTRIB_RW);
    pp.vertexUsseMem = block(SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, ROOM); pp.vertexUsseMemSize = ROOM; sceGxmMapVertexUsseMemory(pp.vertexUsseMem, ROOM, &pp.vertexUsseOffset);
    pp.fragmentUsseMem = block(SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, ROOM); pp.fragmentUsseMemSize = ROOM; sceGxmMapFragmentUsseMemory(pp.fragmentUsseMem, ROOM, &pp.fragmentUsseOffset); if (!ok("sceGxmShaderPatcherCreate", sceGxmShaderPatcherCreate(&pp, &patcher))) return false;
    SceGxmRenderTargetParams tp{}; tp.width = W; tp.height = H; tp.scenesPerFrame = 1; tp.driverMemBlock = -1; if (!ok("sceGxmCreateRenderTarget", sceGxmCreateRenderTarget(&tp, &target))) return false;
    pictures = (unsigned*)gpu(4096 * PLACES, 4096); sceGxmDepthStencilSurfaceInit(&depth, SCE_GXM_DEPTH_STENCIL_FORMAT_S8D24, SCE_GXM_DEPTH_STENCIL_SURFACE_TILED, 32, gpu(32 * 32 * 4, 4096), nullptr);
    indices = (unsigned short*)gpu(8); for (int i = 0; i < 4; i++) indices[i] = i;
    static const float q[24] = {-1, 1, 0, 0, 0, -1, 1, 1, 1, 0, 2, 1, -1, -1, 0, 1, 2, -1, 1, -1, 1, 1, 4, 1}; vertices = (float*)gpu(sizeof q); memcpy(vertices, q, sizeof q);
    for (int i = 0; i < 8; i++) { const float r[4] = {i / 8.f, 1 - i / 8.f, float(i), .5f}; memcpy(&list[i * 4], r, 16); } buffer = (float*)gpu(sizeof list, 256); memcpy(buffer, list, sizeof list);
    // The flat texture, then the cube's six faces, each with its smaller copies: every copy and face can be told apart
    static const unsigned TINT[5] = {0, 0x400000, 0x800000, 0xC00000, 0xFF0000};
    unsigned* t = (unsigned*)gpu(2048, 4096); auto* c = (unsigned*)gpu(6 * 2048, 4096); unsigned at = 0;
    for (int l = 0; l < 5; l++) { int n = 16 >> l; for (int y = 0; y < n; y++) for (int x = 0; x < n; x++) { unsigned s = at + swizzled(x, y); t[s] = 0xFF000000 | TINT[l] | (l ? (y * 255 / n) << 8 | (x * 255 / n) : (y * 17) << 8 | (x * 17) | ((x ^ y) & 3) << 20); for (int f = 0; f < 6; f++) c[f * 512 + s] = 0xFF000000 | (TINT[l] / 2 + 0x100000) | (40 * f + (y * 32 / n)) << 8 | (x * 255 / n); } at += n * n; }
    ok("the texture", sceGxmTextureInitSwizzled(&tex, t, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, 16, 16, 5)); ok("the cube", sceGxmTextureInitCube(&box, c, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, 16, 16, 5));
    auto* d = (float*)gpu(1024, 4096); for (int i = 0; i < 256; i++) d[i] = ((i % 16) * 5 + (i / 16) * 3) % 16 / 15.f; ok("the distances", sceGxmTextureInitLinear(&near, d, SCE_GXM_TEXTURE_FORMAT_F32_R, 16, 16, 1));
    sceGxmTextureSetMinFilter(&near, SCE_GXM_TEXTURE_FILTER_LINEAR); sceGxmTextureSetMagFilter(&near, SCE_GXM_TEXTURE_FILTER_LINEAR); sceGxmTextureSetUAddrMode(&near, SCE_GXM_TEXTURE_ADDR_CLAMP); sceGxmTextureSetVAddrMode(&near, SCE_GXM_TEXTURE_ADDR_CLAMP);
    for (auto* x : {&tex, &box}) { sceGxmTextureSetMinFilter(x, SCE_GXM_TEXTURE_FILTER_LINEAR); sceGxmTextureSetMagFilter(x, SCE_GXM_TEXTURE_FILTER_LINEAR); sceGxmTextureSetMipFilter(x, SCE_GXM_TEXTURE_MIP_FILTER_ENABLED); }
    sceGxmTextureSetUAddrMode(&tex, SCE_GXM_TEXTURE_ADDR_REPEAT); sceGxmTextureSetVAddrMode(&tex, SCE_GXM_TEXTURE_ADDR_REPEAT); return true;
}
static void give(const SceGxmProgram* p, bool vertex) { // whatever it asks for by name
    void* u = nullptr; if (sceGxmProgramGetDefaultUniformBufferSize(p)) vertex ? sceGxmReserveVertexDefaultUniformBuffer(ctx, &u) : sceGxmReserveFragmentDefaultUniformBuffer(ctx, &u);
    static const float U[4] = {.3f, .6f, -.4f, 1.7f}, K[4] = {3, 5, 7, 2};
    for (unsigned i = 0; i < sceGxmProgramGetParameterCount(p); i++) {
        auto* q = sceGxmProgramGetParameter(p, i); const char* n = sceGxmProgramParameterGetName(q); unsigned r = sceGxmProgramParameterGetResourceIndex(q); auto kind = sceGxmProgramParameterGetCategory(q);
        if (kind == SCE_GXM_PARAMETER_CATEGORY_SAMPLER) { auto* t = n[0] == 'b' ? &box : n[0] == 'n' ? &near : &tex; vertex ? sceGxmSetVertexTexture(ctx, r, t) : sceGxmSetFragmentTexture(ctx, r, t); }
        else if (kind == SCE_GXM_PARAMETER_CATEGORY_UNIFORM_BUFFER) { vertex ? sceGxmSetVertexUniformBuffer(ctx, r, buffer) : sceGxmSetFragmentUniformBuffer(ctx, r, buffer); }
        else if (kind == SCE_GXM_PARAMETER_CATEGORY_UNIFORM && u && sceGxmProgramParameterGetContainerIndex(q) == 14 /* the default one */) sceGxmSetUniformDataF(u, q, 0, sceGxmProgramParameterGetComponentCount(q) * sceGxmProgramParameterGetArraySize(q), n[0] == 'u' ? U : n[0] == 'k' ? K : n[0] == 'a' ? list : matrix);
    }
}
// Something to draw over: the default pair of programs, on their own
static void paint() {
    static SceGxmVertexProgram* vp; static SceGxmFragmentProgram* fp;
    if (!vp) {
        auto *vg = (const SceGxmProgram*)shaders["default.v.plain"].data(), *fg = (const SceGxmProgram*)shaders["default.f.plain"].data(); SceGxmShaderPatcherId vi, fi; SceGxmVertexAttribute a[2]{}; int n = 0; SceGxmVertexStream s{24, SCE_GXM_INDEX_SOURCE_INDEX_16BIT};
        sceGxmShaderPatcherRegisterProgram(patcher, vg, &vi); sceGxmShaderPatcherRegisterProgram(patcher, fg, &fi);
        for (auto& [who, at, count] : {std::tuple<const char*, int, int>{"p", 0, 2}, {"v", 8, 4}}) if (auto* q = sceGxmProgramFindParameterByName(vg, who)) a[n++] = {0, (unsigned short)at, SCE_GXM_ATTRIBUTE_FORMAT_F32, (unsigned char)count, (unsigned short)sceGxmProgramParameterGetResourceIndex(q)};
        if (!ok("something to draw over", sceGxmShaderPatcherCreateVertexProgram(patcher, vi, a, n, &s, 1, &vp)) || !ok("something to draw over", sceGxmShaderPatcherCreateFragmentProgram(patcher, fi, SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4, SCE_GXM_MULTISAMPLE_NONE, nullptr, vg, &fp))) return;
    }
    if (!vp || !fp) return;
    sceGxmSetVertexProgram(ctx, vp); sceGxmSetFragmentProgram(ctx, fp); give((const SceGxmProgram*)shaders["default.v.plain"].data(), true); sceGxmSetVertexStream(ctx, 0, vertices); sceGxmSetCullMode(ctx, SCE_GXM_CULL_NONE); sceGxmSetFrontPolygonMode(ctx, SCE_GXM_POLYGON_MODE_TRIANGLE_FILL);
    sceGxmSetFrontDepthFunc(ctx, SCE_GXM_DEPTH_FUNC_ALWAYS); sceGxmSetFrontDepthWriteEnable(ctx, SCE_GXM_DEPTH_WRITE_DISABLED); sceGxmDraw(ctx, SCE_GXM_PRIMITIVE_TRIANGLE_STRIP, SCE_GXM_INDEX_FORMAT_U16, indices, 4);
    sceGxmSetFrontDepthFunc(ctx, SCE_GXM_DEPTH_FUNC_LESS_EQUAL); sceGxmSetFrontDepthWriteEnable(ctx, SCE_GXM_DEPTH_WRITE_ENABLED);
}
static void draw(const std::string& name, const std::string& v, const std::string& f, bool points) {
    if (drawn.count(name)) return;
    if (!shaders.count(v) || !shaders.count(f)) return;
    static int turn; image = pictures + 1024 * (turn++ % PLACES); sceGxmColorSurfaceInit(&surface, SCE_GXM_COLOR_FORMAT_U8U8U8U8_ABGR, SCE_GXM_COLOR_SURFACE_LINEAR, SCE_GXM_COLOR_SURFACE_SCALE_NONE, SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT, W, H, W, image);
    const bool over = name.find("_over") != std::string::npos; keep(Trying, name); auto *vg = (const SceGxmProgram*)shaders[v].data(), *fg = (const SceGxmProgram*)shaders[f].data(); SceGxmShaderPatcherId vi, fi; SceGxmVertexProgram* vp = nullptr; SceGxmFragmentProgram* fp = nullptr;
    auto must = [&](const char* what, int r) { if (r) out("FAIL  %s: %s %08x", name.c_str(), what, r); return !r; };
    if (!must("register", sceGxmShaderPatcherRegisterProgram(patcher, vg, &vi)) || !must("register", sceGxmShaderPatcherRegisterProgram(patcher, fg, &fi))) return;
    SceGxmVertexAttribute a[2]{}; int n = 0; SceGxmVertexStream s{24, SCE_GXM_INDEX_SOURCE_INDEX_16BIT};
    for (auto& [who, at, count] : {std::tuple<const char*, int, int>{"p", 0, 2}, {"v", 8, 4}}) if (auto* q = sceGxmProgramFindParameterByName(vg, who)) a[n++] = {0, (unsigned short)at, SCE_GXM_ATTRIBUTE_FORMAT_F32, (unsigned char)count, (unsigned short)sceGxmProgramParameterGetResourceIndex(q)};
    if (must("vertex program", sceGxmShaderPatcherCreateVertexProgram(patcher, vi, a, n, &s, 1, &vp)) && must("fragment program", sceGxmShaderPatcherCreateFragmentProgram(patcher, fi, SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4, SCE_GXM_MULTISAMPLE_NONE, nullptr, vg, &fp))) {
        for (int i = 0; i < W * H; i++) image[i] = 0x80402010;
        if (must("begin", sceGxmBeginScene(ctx, 0, target, nullptr, nullptr, nullptr, &surface, &depth))) {
            if (over) paint();
            sceGxmSetVertexProgram(ctx, vp); sceGxmSetFragmentProgram(ctx, fp); give(vg, true); give(fg, false); sceGxmSetVertexStream(ctx, 0, vertices); sceGxmSetCullMode(ctx, SCE_GXM_CULL_NONE);
            sceGxmSetFrontPolygonMode(ctx, points ? SCE_GXM_POLYGON_MODE_POINT : SCE_GXM_POLYGON_MODE_TRIANGLE_FILL); must("draw", sceGxmDraw(ctx, points ? SCE_GXM_PRIMITIVE_POINTS : SCE_GXM_PRIMITIVE_TRIANGLE_STRIP, SCE_GXM_INDEX_FORMAT_U16, indices, 4));
            must("end", sceGxmEndScene(ctx, nullptr, nullptr)); sceGxmFinish(ctx); keep(Picture, name, image, W * H * 4); out("SEEN  %-28s %08x %08x %08x", name.c_str(), image[2 * W + 3], image[7 * W + 12], image[13 * W + 6]);
        }
    }
    if (vp) sceGxmShaderPatcherReleaseVertexProgram(patcher, vp);
    if (fp) sceGxmShaderPatcherReleaseFragmentProgram(patcher, fp);
    sceGxmShaderPatcherUnregisterProgram(patcher, vi); sceGxmShaderPatcherUnregisterProgram(patcher, fi);
}

int main() {
    sceIoMkdir(DIR, 0777); screen_open(); look_back(); const bool before = !shaders.empty(), there = all_there();
    out(before ? "Going on from last time: only what's new needs doing." : "This takes a few minutes. Leave it until it says it's finished."); int w = sceKernelCreateThread("watch", watch, 0x10000100, 0x4000, 0, 0, nullptr); sceKernelStartThread(w, 0, nullptr);
    if (!there && find_compiler()) { int t = sceKernelCreateThread("compile", compile_all, 0x10000100, 0x200000, 0, 0, nullptr), r; sceKernelStartThread(t, 0, nullptr); sceKernelWaitThreadEnd(t, &r, nullptr); }
    if (!shaders.empty() && start()) {
        for (std::string end : {".plain", ".fast"}) for (auto& c : CASES) draw(c.name + end, (c.v ? c.name : std::string("default")) + ".v" + end, (c.f ? c.name : std::string("default")) + ".f" + end, !strcmp(c.name, "v_point"));
        out("Finished. Saved to " DIR "/results.bin");
    }
    patient = true; out("Press Start to finish."); for (SceCtrlData c{}; !(c.buttons & SCE_CTRL_START);) { sceCtrlReadBufferPositive(0, &c, 1); sceDisplayWaitVblankStart(); }
    sceKernelExitProcess(0);
}
