// SPDX-License-Identifier: GPL-3.0-or-later
// Draws what a program asks SceGxm for, with Vulkan. A frame's scenes are sent to the graphics processor together, and
// their pictures stay there: later scenes and the screen use them where they are. The Vita's own memory, where they
// ought to be, is guarded meanwhile, and they're put there if anything else reads it.
#pragma once
#include "gxp.h"
#include "texture.h"
#include <functional>
#include <memory>

namespace gxm {
struct Scene { Surface color; bool has_color = false; DepthSurface kept; float depth = 1; u8 stencil = 0; u32 width = 0, height = 0, samples = 1; bool each = false; }; // each: every sample's coloured by itself, not only covered
struct Stencil { u32 func = 0x0E000000, fail = 0, depth_fail = 0, pass = 0; u8 compare = 255, write = 255, ref = 0; };
struct State {                                   // the values are SceGxm's own
    Stencil stencil[2]; u32 depth_func = 0x00C00000; bool depth_write = true, fragment_on = true, two_sided = false, viewport_on = true;
    u32 polygon = 0, cull = 0; i32 bias_factor = 0, bias_units = 0;
    float viewport[6]{};                         // x offset, x scale, y ..., z ...
    u32 clip_mode = 0, clip[4]{};                // x0, y0, x1, y1, inclusive
};
struct VertexProgram {
    struct Attribute { u16 stream, offset; u8 format, components; u16 reg; }; struct Stream { u16 stride, source; };
    std::shared_ptr<gxp::Program> code; u32 header = 0; u64 id = 0; std::vector<Attribute> attributes; std::vector<Stream> streams; u32 refs = 1;
};
struct FragmentProgram {
    std::shared_ptr<gxp::Program> code; u32 header = 0; u64 id = 0; bool blend = false; u8 mask = 15, color_func = 0, alpha_func = 0, color_src = 1, color_dst = 0, alpha_src = 1, alpha_dst = 0; u32 refs = 1; bool sets_mask = false;
};
struct Draw {
    u32 primitive, index_format, indices, count, instances = 1; const VertexProgram* vp; const FragmentProgram* fp;
    u32 streams[16]{}, vertex_uniforms = 0, fragment_uniforms = 0; const u32 *vertex_blocks = nullptr, *fragment_blocks = nullptr; Texture textures[16]{}; const State* state; const Texture* vertex_textures = nullptr; // 16 of them
    const u8 *vertex_data = nullptr, *fragment_data = nullptr; // the uniforms, if they've been copied
};
class Renderer {
public:
    virtual ~Renderer() = default;
    virtual void begin(const Scene&) = 0;
    virtual void draw(const Draw&) = 0;          // problems are reported, not thrown
    virtual void end() = 0;
    virtual void soon(const Scene&, const Draw&) {} // this will be drawn before long, so get ready for it
    virtual std::string device() const = 0;
    virtual std::string report() = 0;            // what it's done since the last one, for the log
    // The program shows this memory on the screen (0: nothing we could have drawn). While `showing`, the picture's in the graphics
    // processor: ask for it with `shown`, which gives the newest that's ready, once each. Otherwise it's in the Vita's memory.
    virtual void show(u32 base, u32 width, u32 height, u32 pitch) = 0;
    virtual bool showing() const = 0;
    virtual bool shown(std::vector<u32>& pixels, u32& width, u32& height) = 0;
    // For what the program hears when a scene's finished. With a thread of its own, drawing comes some time after it's asked for.
    virtual void tell(u32 addr, u32 value) = 0;  // writes this when everything so far is drawn
    virtual u64 asked() const { return 0; }      // a number for everything so far; it's finished when `finished` reaches it
    virtual u64 finished() const { return 0; }
    virtual void settle() {}                     // waits for all of it
};
// Throws Error if this machine has no usable Vulkan. `problem` hears about each thing that couldn't be drawn, once.
// `keep`: a file for what takes long to make, so it's quicker next time. `apart`: on a thread of its own.
std::unique_ptr<Renderer> make_renderer(Memory& m, std::function<void(const std::string&)> problem, const std::string& keep, bool apart);
}
