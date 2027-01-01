// SPDX-License-Identifier: GPL-3.0-or-later
// Asks a real Vita about what couldn't be settled by reading games: instructions of its graphics chip that are used so seldom
// that their meaning can't be told (programs.py makes the shaders), and the echoes and rooms that its sound engine has ready
// made. It draws with each shader, plays one click through each effect, and keeps what comes out, all in one file:
// ux0:data/vitamink-questions/results.bin. If one of them hangs the graphics chip, starting again goes on from the next.
#include <cmath>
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
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/motion.h>
#include <psp2/ngs.h>
#include <psp2/sysmodule.h>
#include "screen.h"
#include "programs.h"

extern "C" { int _newlib_heap_size_user = 96 << 20; }
#define DIR "ux0:data/vitamink-questions"
static volatile unsigned lines; static volatile bool patient;
static void append(const char* file, const void* p, unsigned n) { int f = sceIoOpen(file, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_APPEND, 0777); if (f >= 0) { sceIoWrite(f, p, n); sceIoClose(f); } }
static void out(const char* f, ...) { char b[256]; va_list a; va_start(a, f); vsnprintf(b, sizeof b - 1, f, a); va_end(a); screen_line(b); sceClibPrintf("%s\n", b); strcat(b, "\n"); append(DIR "/results.txt", b, strlen(b)); lines = lines + 1; }
static int watch(SceSize, void*) {
    unsigned last = lines; for (int quiet = 0;; quiet++) { sceKernelDelayThread(1000000); if (last != lines || patient) { last = lines; quiet = 0; } if (quiet == 30) { out("STUCK: start this again, and it'll go on from the next one"); sceKernelDelayThread(3000000); sceKernelExitProcess(0); } }
}

// ---- The file: records, one after another
enum Kind : unsigned { Shader, Problem, Compiled, Trying, Picture, Fact, Sound }; // (the first three are only in tests/shadertest's files)
struct Record { char name[40]; unsigned kind, size; };
static std::map<std::string, std::vector<unsigned char>> shaders; static std::map<std::string, bool> drawn, refused;
static void keep(Kind k, const std::string& name, const void* p = nullptr, unsigned n = 0) {
    std::vector<unsigned char> b(sizeof(Record) + ((n + 3) & ~3u)); Record r{}; strncpy(r.name, name.c_str(), 39); r.kind = k; r.size = n; memcpy(b.data(), &r, sizeof r); if (n) memcpy(b.data() + sizeof r, p, n); append(DIR "/results.bin", b.data(), b.size());
}
static void look_back() { // at what an earlier run got done
    int f = sceIoOpen(DIR "/results.bin", SCE_O_RDONLY, 0); if (f < 0) return;
    for (Record r; sceIoRead(f, &r, sizeof r) == (int)sizeof r;) {
        r.name[39] = 0; if (r.size > 1 << 22) break;
        std::vector<unsigned char> d((r.size + 3) & ~3u); if (sceIoRead(f, d.data(), d.size()) != (int)d.size()) break;
        if (r.kind == Shader) shaders[r.name] = d; else if (r.kind == Problem) refused[r.name] = true; else if (r.kind >= Trying) drawn[r.name] = true;
    }
    sceIoClose(f);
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
        auto *vg = (const SceGxmProgram*)shaders["v"].data(), *fg = (const SceGxmProgram*)shaders["same"].data(); SceGxmShaderPatcherId vi, fi; SceGxmVertexAttribute a[2]{}; int n = 0; SceGxmVertexStream s{24, SCE_GXM_INDEX_SOURCE_INDEX_16BIT};
        sceGxmShaderPatcherRegisterProgram(patcher, vg, &vi); sceGxmShaderPatcherRegisterProgram(patcher, fg, &fi);
        for (auto& [who, at, count] : {std::tuple<const char*, int, int>{"p", 0, 2}, {"v", 8, 4}}) if (auto* q = sceGxmProgramFindParameterByName(vg, who)) a[n++] = {0, (unsigned short)at, SCE_GXM_ATTRIBUTE_FORMAT_F32, (unsigned char)count, (unsigned short)sceGxmProgramParameterGetResourceIndex(q)};
        if (!ok("something to draw over", sceGxmShaderPatcherCreateVertexProgram(patcher, vi, a, n, &s, 1, &vp)) || !ok("something to draw over", sceGxmShaderPatcherCreateFragmentProgram(patcher, fi, SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4, SCE_GXM_MULTISAMPLE_NONE, nullptr, vg, &fp))) return;
    }
    if (!vp || !fp) return;
    sceGxmSetVertexProgram(ctx, vp); sceGxmSetFragmentProgram(ctx, fp); give((const SceGxmProgram*)shaders["v"].data(), true); sceGxmSetVertexStream(ctx, 0, vertices); sceGxmSetCullMode(ctx, SCE_GXM_CULL_NONE); sceGxmSetFrontPolygonMode(ctx, SCE_GXM_POLYGON_MODE_TRIANGLE_FILL);
    sceGxmSetFrontDepthFunc(ctx, SCE_GXM_DEPTH_FUNC_ALWAYS); sceGxmSetFrontDepthWriteEnable(ctx, SCE_GXM_DEPTH_WRITE_DISABLED); sceGxmDraw(ctx, SCE_GXM_PRIMITIVE_TRIANGLE_STRIP, SCE_GXM_INDEX_FORMAT_U16, indices, 4);
    sceGxmSetFrontDepthFunc(ctx, SCE_GXM_DEPTH_FUNC_LESS_EQUAL); sceGxmSetFrontDepthWriteEnable(ctx, SCE_GXM_DEPTH_WRITE_ENABLED);
}
static void draw(const std::string& name, const std::string& v, const std::string& f, bool points) {
    if (drawn.count(name)) return;
    if (!shaders.count(v) || !shaders.count(f)) return;
    static int turn; image = pictures + 1024 * (turn++ % PLACES); sceGxmColorSurfaceInit(&surface, SCE_GXM_COLOR_FORMAT_U8U8U8U8_ABGR, SCE_GXM_COLOR_SURFACE_LINEAR, SCE_GXM_COLOR_SURFACE_SCALE_NONE, SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT, W, H, W, image);
    const bool over = false; keep(Trying, name); auto *vg = (const SceGxmProgram*)shaders[v].data(), *fg = (const SceGxmProgram*)shaders[f].data(); SceGxmShaderPatcherId vi, fi; SceGxmVertexProgram* vp = nullptr; SceGxmFragmentProgram* fp = nullptr;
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

// ---- Sound: one click, played through an effect, and what comes out over the next second and a half
constexpr int GRAIN = 512, RATE = 48000; static SceNgsHSynSystem synth;
struct Rack { SceNgsHRack rack = 0; SceNgsHVoice voice = 0; void* room = nullptr; };
static bool said(const char* what, int r) { if (r < 0) out("SEEN  %s: %08x", what, r); return r >= 0; }
static Rack make(const char* name, const SceNgsVoiceDefinition* d, int channels) {
    Rack k; SceNgsRackDescription q{}; q.voice_definition = d; q.voice_count = 1; q.channels_per_voice = channels; q.max_patches_per_input = 2; q.patches_per_output = 2; SceSize n = 0;
    if (!d || !said(name, sceNgsRackGetRequiredMemorySize(synth, &q, &n))) return k;
    k.room = memalign(256, n); SceNgsBufferInfo b{k.room, n}; if (said(name, sceNgsRackInit(synth, &b, &q, &k.rack))) said(name, sceNgsRackGetVoiceHandle(k.rack, 0, &k.voice));
    return k;
}
static void join(SceNgsHVoice a, SceNgsHVoice b, bool right = false) { SceNgsPatchSetupInfo q{a, 0, -1, b, 0}; SceNgsHPatch p = 0; if (!said("join", sceNgsPatchCreateRouting(&q, &p))) return; SceNgsVolumeMatrix m{}; if (right) m.matrix[0][1] = 1; else m.matrix[0][0] = m.matrix[1][1] = 1; said("volume", sceNgsVoicePatchSetVolumesMatrix(p, &m)); }
static short *click, *tone;
struct Pcm { unsigned id, size; struct { const void* data; int bytes; short loops, next; } buffer[4]; float rate, scale; int skip, limit, unknown; unsigned char channels, map[2], type; int last; }; static_assert(sizeof(Pcm) == 84);
static void through(const std::string& name, const SceNgsVoiceDefinition* d, const void* settings, unsigned size, const short* what, int frames, int grains, bool state, bool right = false, int bypass = 0) { // bypass: -1 to leave it as it starts
    if (drawn.count(name)) return;
    keep(Trying, name); Rack from = make("the player", sceNgsVoiceDefGetSimpleVoice(), 1), by = make(name.c_str(), d, 2), to = make("the master", sceNgsVoiceDefGetMasterBuss(), 2); std::vector<short> all;
    if (from.voice && by.voice && to.voice) {
        for (auto v : {from.voice, by.voice, to.voice}) said("init", sceNgsVoiceInit(v, nullptr, SCE_NGS_VOICE_INIT_ALL)); join(from.voice, by.voice, right); join(by.voice, to.voice);
        struct { SceNgsModuleParamHeader h; Pcm p; } s{}; s.h.module_index = 0; s.h.channel_index = -1; s.p = {0x01015CE6, sizeof(Pcm), {{what, frames * 2, 0, -1}, {nullptr, 0, 0, -1}, {nullptr, 0, 0, -1}, {nullptr, 0, 0, -1}}, RATE, 1, 0, 0, 0, 1, {0, 0}, 0, 0}; SceInt32 bad = 0;
        said("the click", sceNgsVoiceSetParamsBlock(from.voice, &s.h, sizeof s, &bad));
        if (settings) { std::vector<unsigned char> b(8 + size); SceNgsModuleParamHeader h{1, -1}; memcpy(b.data(), &h, 8); memcpy(b.data() + 8, settings, size); int r = sceNgsVoiceSetParamsBlock(by.voice, (SceNgsModuleParamHeader*)b.data(), b.size(), &bad); if (r < 0 || bad) out("SEEN  %s: settings %08x, %d wrong", name.c_str(), r, int(bad)); }
        if (bypass >= 0) sceNgsVoiceBypassModule(by.voice, 1, bypass); for (auto v : {to.voice, by.voice, from.voice}) said("play", sceNgsVoicePlay(v));
        static short grain[GRAIN * 2];
        for (int i = 0; i < grains; i++) {
            if (!said("update", sceNgsSystemUpdate(synth))) break;
            if (sceNgsVoiceGetStateData(to.voice, 1, grain, sizeof grain) < 0) memset(grain, 0, sizeof grain);
            all.insert(all.end(), grain, grain + GRAIN * 2); if (state && i % 8 == 7) { unsigned at[4] = {}; int r = sceNgsVoiceGetStateData(by.voice, 1, at, 16); keep(Fact, name + ".state" + std::to_string(i), at, 16); if (i == 7) out("SEEN  %s: %08x: %08x %08x %08x %08x", name.c_str(), r, at[0], at[1], at[2], at[3]); }
        }
        while (all.size() > 2 && !all[all.size() - 1] && !all[all.size() - 2]) all.resize(all.size() - 2);
        for (auto v : {from.voice, by.voice, to.voice}) sceNgsVoiceKill(v);
        sceNgsSystemUpdate(synth);
    }
    for (Rack* k : {&from, &by, &to}) { if (k->rack) sceNgsRackRelease(k->rack, nullptr); free(k->room); } // (with nothing to call back, it's done when it returns)
    keep(Sound, name, all.data(), all.size() * 2); int loud = 0; for (short x : all) loud = std::max(loud, abs(int(x))); out("HEARD %-18s %5d ms, up to %d", name.c_str(), int(all.size() / 96), loud);
}
static void sounds() {
    if (!said("the sound engine", sceSysmoduleLoadModule(SCE_SYSMODULE_NGS))) return;
    SceNgsSystemInitParams p{8, 32, GRAIN, RATE, 0}; SceSize n = 0; if (!said("its size", sceNgsSystemGetRequiredMemorySize(&p, &n))) return;
    if (!said("starting it", sceNgsSystemInit(memalign(256, n), n, &p, &synth))) return;
    click = (short*)memalign(256, 4096); memset(click, 0, 4096); click[0] = 16000; tone = (short*)memalign(256, RATE * 2); for (int i = 0; i < RATE; i++) tone[i] = short(16000 * sinf(i * 2 * 3.14159265f * 440 / RATE) * (i < RATE / 2 ? 1 : .1f));
    // Which kinds of settings have ready-made ones, and what they are
    std::map<unsigned, std::vector<std::vector<unsigned char>>> ready;
    for (unsigned id = 0x5CD0; id < 0x5CF8; id++) {
        SceUInt32 count = 0; int r = sceNgsModuleGetNumPresets(synth, id, &count); if (r < 0 || !count) { r = r < 0 ? r : 0; if (r >= 0) keep(Fact, "none." + std::to_string(id), &r, 4); continue; }
        out("SEEN  %04x has %u", id, unsigned(count));
        for (unsigned i = 0; i < count && i < 64; i++) { std::vector<unsigned char> b(1024, 0xAA); SceNgsBufferInfo q{b.data(), b.size()}; r = sceNgsModuleGetPreset(synth, id, i, &q); if (r < 0) { out("SEEN  %04x %u: %08x", id, i, r); continue; } unsigned size; memcpy(&size, &b[4], 4); if (size < 8 || size > 1024) size = 1024; b.resize(size); keep(Fact, "ready." + std::to_string(id) + "." + std::to_string(i), b.data(), size); ready[id].push_back(b); }
    }
    // What each effect takes, and what it starts with
    struct { const char* name; const SceNgsVoiceDefinition* d; } all[] = {{"delay", sceNgsVoiceDefGetDelayBuss()}, {"reverb", sceNgsVoiceDefGetReverbBuss()}, {"pitch", sceNgsVoiceDefGetPitchShiftBuss()}, {"pauser", sceNgsVoiceDefGetPauserBuss()}, {"envelope", sceNgsVoiceDefGetEnvelopeBuss()}, {"distortion", sceNgsVoiceDefGetDistortionBuss()}, {"eq", sceNgsVoiceDefGetEqBuss()}, {"compressor", sceNgsVoiceDefGetCompressorBuss()}};
    for (auto& x : all) { Rack k = make(x.name, x.d, 2); if (!k.voice) continue; sceNgsVoiceInit(k.voice, nullptr, SCE_NGS_VOICE_INIT_ALL); SceNgsVoiceInfo i{}; sceNgsVoiceGetInfo(k.voice, &i); keep(Fact, std::string("info.") + x.name, &i, sizeof i);
        for (unsigned m = 0; m < i.num_modules && m < 12; m++) for (unsigned id = 0x5CD0; id < 0x5CF8; id++) { SceNgsBufferInfo b{}; if (sceNgsVoiceLockParams(k.voice, m, 0x01010000 | id, &b) < 0) continue; if (b.data && b.size <= 4096) keep(Fact, std::string("start.") + x.name + "." + std::to_string(m) + "." + std::to_string(id), b.data, b.size); out("SEEN  %s part %u takes %04x: %u bytes", x.name, m, id, unsigned(b.size)); sceNgsVoiceUnlockParams(k.voice, m); }
        sceNgsRackRelease(k.rack, nullptr); free(k.room); }
    constexpr int LONG = RATE * 3 / 2 / GRAIN;
    through("plain", sceNgsVoiceDefGetMixerBuss(), nullptr, 0, click, 512, 4, false);
    for (auto [id, d] : {std::pair{0x5CEBu, sceNgsVoiceDefGetDelayBuss()}, {0x5CE7u, sceNgsVoiceDefGetReverbBuss()}}) { unsigned i = 0; for (auto& b : ready[id]) through((id == 0x5CEB ? "echo" : "room") + std::to_string(i++), d, b.data(), b.size(), click, 512, LONG, false); }
    // One echo of our own, with each of its numbers changed by itself
    static const float START[7] = {100, .5f, 0, 0, 23500, 0, 0}, OTHER[7][3] = {{10, .1f, 400}, {1, .25f, -.5f}, {.5f, 1, -.5f}, {1, 2, 3}, {2000, 500, 8000}, {.5f, 1, -.5f}, {.5f, 1, -.5f}};
    for (int k = -1; k < 7; k++) for (int j = 0; j < (k < 0 ? 1 : 3); j++) {
        float s[32 * 2]{}; for (int c = 0; c < 2; c++) { float* q = s + c * 32; const unsigned h[2] = {0x01015CEB, 128}; memcpy(q, h, 8); q[2] = 0; q[3] = 1; memcpy(q + 4, START, sizeof START); for (int t = 1; t < 4; t++) q[4 + t * 7 + 4] = 23500; if (k == 3) { int whole = int(OTHER[k][j]); memcpy(q + 4 + k, &whole, 4); } else if (k >= 0) q[4 + k] = OTHER[k][j]; }
        through(k < 0 ? "tap" : "tap" + std::to_string(k) + "." + std::to_string(j), sceNgsVoiceDefGetDelayBuss(), s, 128, click, 512, LONG, false);
    }
    // The room's other side; what each effect does when it's been told nothing; and each kind of filter, with the same numbers
    if (!ready[0x5CE7].empty()) { auto& b = ready[0x5CE7][0]; through("room.right", sceNgsVoiceDefGetReverbBuss(), b.data(), b.size(), click, 512, LONG, false, true); }
    for (auto& x : all) through(std::string("untold.") + x.name, x.d, nullptr, 0, click, 512, 40, false, false, -1);
    for (unsigned kind = 0; kind < 14; kind++) for (int j = 0; j < 2; j++) {
        struct Band { unsigned kind; float hz, q, db; }; struct { unsigned id, size; Band b[4]; } s{0x01015CEC, 72, {{kind, 1000, j ? 2.f : 1.f, j ? 6.f : 0.f}, {0, 1000, 1, 0}, {0, 1000, 1, 0}, {0, 1000, 1, 0}}};
        through("filter" + std::to_string(kind) + "." + std::to_string(j), sceNgsVoiceDefGetEqBuss(), &s, sizeof s, click, 512, 20, false);
    }
    static const float DIRT[5][6] = {{4, 0, .25f, 0, 1, 0}, {4, .5f, .25f, 0, 1, 0}, {4, 1, .25f, 0, 1, 0}, {1, .5f, 1, 0, 1, 0}, {2, 0, 1, .1f, 1, 0}};
    for (int k = 0; k < 5; k++) { struct { unsigned id, size; float v[6]; } s{0x01015CE2, 32, {}}; memcpy(s.v, DIRT[k], 24); through("dirt" + std::to_string(k), sceNgsVoiceDefGetDistortionBuss(), &s, 32, tone, 4800, 10, false); }
    const unsigned squash[10] = {0x01015CE1, 40, 0x3E800000, 0xC1A00000, 0x3BA3D70A, 0x3DCCCCCD, 0, 1, 0, 0}; // a quarter, from -20 dB, 5 and 100 ms
    through("meter", sceNgsVoiceDefGetCompressorBuss(), squash, 40, tone, RATE, RATE / GRAIN, true);
}

// ---- Which way it's held: what it says for each of a few ways, and while it's being turned
static void held() {
    if (drawn.count("held.0")) return; // that's been asked
    static const char* const WAYS[] = {"flat on a table, screen up", "upright, facing you, as if on a stand", "upright, but resting on its left end (the end with the arrow buttons)", "flat on a table again, but turned a quarter to the left, so that its top edge points left"};
    sceMotionStartSampling(); sceMotionSetTiltCorrection(1); sceMotionSetDeadband(1);
    auto press = [] { SceCtrlData c{}; do { sceCtrlReadBufferPositive(0, &c, 1); sceDisplayWaitVblankStart(); if (c.buttons & SCE_CTRL_START) return false; } while (c.buttons & SCE_CTRL_CROSS); do { sceCtrlReadBufferPositive(0, &c, 1); sceDisplayWaitVblankStart(); if (c.buttons & SCE_CTRL_START) return false; } while (!(c.buttons & SCE_CTRL_CROSS)); return true; };
    patient = true; out("Now, which way is it held? For each of these, hold it still, then press X. (Start skips them.)");
    for (int i = 0; i < 4; i++) {
        out("%d of 5: %s.", i + 1, WAYS[i]); if (!press()) { patient = false; return; }
        sceKernelDelayThread(700000); if (i == 0) { sceMotionReset(); sceKernelDelayThread(500000); }
        SceMotionState m; sceMotionGetState(&m); keep(Fact, "held." + std::to_string(i), &m, sizeof m); out("SEEN  held %d: %.2f %.2f %.2f, turn %.2f %.2f %.2f %.2f", i, double(m.acceleration.x), double(m.acceleration.y), double(m.acceleration.z), double(m.deviceQuat.x), double(m.deviceQuat.y), double(m.deviceQuat.z), double(m.deviceQuat.w));
    }
    out("5 of 5: put it flat on the table, press X, then slowly turn it to the left, like a steering wheel, for 3 seconds."); if (press()) { std::vector<SceMotionState> all; for (int i = 0; i < 36; i++) { SceMotionState m; sceMotionGetState(&m); all.push_back(m); sceKernelDelayThread(100000); } keep(Fact, "turned", all.data(), all.size() * sizeof all[0]); out("SEEN  turned"); }
    patient = false;
}

int main() {
    sceIoMkdir("ux0:data", 0777); sceIoMkdir(DIR, 0777); screen_open(); look_back();
    out(drawn.empty() ? "This takes a minute or two. Leave it until it says it's finished." : "Going on from last time: only what's new needs doing."); int w = sceKernelCreateThread("watch", watch, 0x10000100, 0x4000, 0, 0, nullptr); sceKernelStartThread(w, 0, nullptr);
    sounds();
    shaders["v"].assign((const unsigned char*)VERTEX, (const unsigned char*)VERTEX + sizeof VERTEX);
    for (auto& q : QUESTIONS) { auto& s = shaders[q.name]; s.assign((const unsigned char*)BASE, (const unsigned char*)BASE + sizeof BASE); memcpy(&s[AT], q.code, sizeof q.code); }
    if (start()) for (auto& q : QUESTIONS) draw(q.name, "v", q.name, false);
    held(); patient = true; out("Finished. Saved to " DIR "/results.bin"); out("Press Start to finish."); for (SceCtrlData c{}; !(c.buttons & SCE_CTRL_START);) { sceCtrlReadBufferPositive(0, &c, 1); sceDisplayWaitVblankStart(); }
    sceKernelExitProcess(0);
}
