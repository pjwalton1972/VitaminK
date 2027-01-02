// SPDX-License-Identifier: GPL-3.0-or-later
#include "renderer.h"
#include "spirv.h"
#include "apart.h"
#include "formats.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <mutex>
#include <set>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <dlfcn.h>
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

namespace gxm {
#include "copy.inc"
// Vulkan is loaded when first wanted: the rest of the emulator runs without it.
#define GLOBAL_FUNCTIONS(X) X(CreateInstance)
#define INSTANCE_FUNCTIONS(X) X(DestroyInstance) X(EnumeratePhysicalDevices) X(EnumerateDeviceExtensionProperties) X(GetPhysicalDeviceProperties) X(GetPhysicalDeviceFeatures) X(GetPhysicalDeviceMemoryProperties) \
    X(GetPhysicalDeviceQueueFamilyProperties) X(GetPhysicalDeviceFormatProperties) X(CreateDevice) X(GetDeviceProcAddr)
#define DEVICE_FUNCTIONS(X) X(DestroyDevice) X(DeviceWaitIdle) X(QueueWaitIdle) X(GetFenceStatus) X(CmdCopyImage) X(GetDeviceQueue) X(CreateCommandPool) X(DestroyCommandPool) X(ResetCommandPool) X(AllocateCommandBuffers) X(BeginCommandBuffer) X(EndCommandBuffer) X(QueueSubmit) \
    X(CreateFence) X(DestroyFence) X(WaitForFences) X(ResetFences) X(CreateBuffer) X(DestroyBuffer) X(GetBufferMemoryRequirements) X(BindBufferMemory) X(CreateImage) X(DestroyImage) X(GetImageMemoryRequirements) X(BindImageMemory) \
    X(AllocateMemory) X(FreeMemory) X(MapMemory) X(InvalidateMappedMemoryRanges) X(CreateImageView) X(DestroyImageView) X(CreateSampler) X(DestroySampler) X(CreateRenderPass) X(DestroyRenderPass) X(CreateFramebuffer) X(DestroyFramebuffer) \
    X(CreateShaderModule) X(DestroyShaderModule) X(CreateDescriptorSetLayout) X(DestroyDescriptorSetLayout) X(CreatePipelineLayout) X(DestroyPipelineLayout) X(CreateGraphicsPipelines) X(CreatePipelineCache) X(DestroyPipelineCache) X(GetPipelineCacheData) X(DestroyPipeline) X(CreateDescriptorPool) \
    X(DestroyDescriptorPool) X(ResetDescriptorPool) X(AllocateDescriptorSets) X(UpdateDescriptorSets) X(CmdPipelineBarrier) X(CmdCopyBufferToImage) X(CmdCopyImageToBuffer) X(CmdBeginRenderPass) X(CmdEndRenderPass) \
    X(CmdBindPipeline) X(CmdBindDescriptorSets) X(CmdBindVertexBuffers) X(CmdBindIndexBuffer) X(CmdDrawIndexed) X(CmdDraw) X(CmdPushConstants) X(CmdSetViewport) X(CmdSetScissor) X(CmdSetDepthBias) X(CmdSetStencilReference) \
    X(CmdSetStencilCompareMask) X(CmdSetStencilWriteMask)
#define X(n) static PFN_vk##n vk##n;
GLOBAL_FUNCTIONS(X) INSTANCE_FUNCTIONS(X) DEVICE_FUNCTIONS(X)
#undef X
static void check(VkResult r, const char* what) { if (r < 0) throw Error(fmt("Vulkan couldn't %s (%d)", what, int(r))); }

class Vulkan final : public Renderer {
    struct Buffer { VkBuffer b{}; VkDeviceMemory m{}; u8* p = nullptr; VkDeviceSize size = 0, used = 0; bool coherent = true; };
    struct Image { VkImage i{}; VkDeviceMemory m{}; VkImageView v{}; };
    struct Cut { Image im; VkFramebuffer fb{}; u64 made = ~0ull; std::map<u32, VkImageView> views; }; // part of a picture, or all of it in another form
    struct Canvas { Surface s; u32 much = 0; Image im; bool newer = false; u64 sum = 0, used = 0, changed = 0; std::map<u32, VkImageView> views; std::map<std::array<u32, 4>, Cut> cuts; bool again = false; }; // newer: than the Vita's memory. sum: of that memory, when they were last the same
    struct Far { Image im; VkFramebuffer fb{}; u64 made = 0; std::map<u32, VkImageView> views; };
    struct Deep {
        DepthSurface s; u32 w = 0, h = 0, samples = 1; Image im; VkImageView only{}; bool newer = false, kept = false; u64 sum = 0, used = 0, changed = 0; std::map<u64, Far> fars;
        u32 across() const { return samples == 4 ? 2 : 1; } u32 down() const { return samples > 1 ? 2 : 1; } u32 bytes() const { return depth_size(s, w * across(), h * down()); }
    };
    struct Rough { Image smooth, before; u64 used = 0; };  // for smoothed edges: every sample, and what was there before
    struct Shown { VkCommandBuffer cmd{}; VkFence fence{}; Buffer to; u32 w = 0, h = 0; u64 n = 0; bool busy = false; };
    struct Batch { VkCommandPool pool{}; std::vector<VkCommandBuffer> cmds; size_t used = 0; std::vector<Buffer> chunks; size_t chunk = 0; std::vector<VkDescriptorPool> pools; size_t pool_i = 0; VkFence fence{}; bool busy = false; u32 scenes = 0; std::vector<std::function<void()>> rubbish, after; }; // after: for as soon as it's been drawn
    static constexpr u32 BATCHES = 3; struct Seen { VkImageView v{}; bool blunt = false, cube = false; };
    struct Cached { Image im; bool blunt = false; u64 hash = 0, checked = 0, used = 0; u32 w = 0, h = 0; bool cube = false, bad = false; bool made = false; };
    static constexpr VkFormat FORMAT[5] = {VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R16G16B16A16_SFLOAT, VK_FORMAT_R32G32B32A32_SFLOAT, VK_FORMAT_R32_SFLOAT, VK_FORMAT_R32G32_UINT}; static constexpr u32 PIXEL[5] = {4, 8, 16, 4, 8}; // by how much detail they have. The fourth is for textures of one float; the last is RAW
    static constexpr VkDeviceSize CHUNK = 8 << 20;
public:
    Vulkan(Memory& m, std::function<void(const std::string&)> problem, const std::string& keep) : mem_(m), problem_(std::move(problem)), keep_file_(keep) { try { start(); } catch (...) { stop(); throw; } }
    ~Vulkan() override { stop(); }
    std::string device() const override { return name_; }

    void begin(const Scene& s) override {
        if (batch().scenes >= 48) flush();
        scene_ = s; scene_n_++; scenes_++; open_ = true; batch().scenes++; bound_pipeline_ = {}; set_key_.clear(); for_vertices_ = false;
        tidy(); cmd_[0] = command(); cmd_[1] = command();
        std::tie(samples_, much_) = detail_of(s); fed_ = read_while_drawn(s);
        const bool many = samples_ > 1; VkCommandBuffer c = cmd_[0];
        // Where the colours go, and what was there before, which the hardware starts from
        canvas_ = nullptr; Image* onto;
        if (s.has_color) {
            passed_on_ = 0; claim(s.color.data, surface_bytes(s.color), &s.color, nullptr); Canvas& v = canvas(s.color, much_); canvas_ = &v; onto = &v.im;
            VkImageLayout now = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            if (passed_on_) {
                turn(c, v.im.i, v.again ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL); now = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
                VkBufferImageCopy r{}; r.bufferRowLength = s.color.stride; r.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}; r.imageExtent = {s.width, passed_on_, 1}; vkCmdCopyBufferToImage(c, relay_.b, v.im.i, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &r);
            } else if (!v.newer && !(v.sum && v.sum == sum_of(s.color.data, surface_bytes(s.color)))) {
                VkDeviceSize off; Buffer& b = take(VkDeviceSize(s.width) * s.height * PIXEL[much_], 16, off); load_surface(mem_, s.color, much_, b.p + off);
                turn(c, v.im.i, v.again ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL); copy_in(b.b, off, v.im.i, s.width, s.height, 1); now = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            }
            v.again = false;
            if (many) {
                Rough& r = rough(s.width, s.height); turn(c, v.im.i, now, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL); turn(c, r.before.i, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL); copy(c, v.im.i, r.before.i, s.width, s.height);
                turn(c, r.before.i, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL); now = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            }
            turn(c, v.im.i, now, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        } else { onto = &blank(s.width, s.height); turn(c, onto->i, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL); }
        // And the distances
        const bool named = s.kept.load || s.kept.store; if (named) claim(s.kept.data, depth_size(s.kept, across() * s.width, down() * s.height), nullptr, &s.kept);
        Deep& d = deep(named ? s.kept : DepthSurface{}, s.width, s.height); deep_ = &d; bool load = false;
        if (s.kept.load) {
            load = d.kept && (d.newer || (d.sum && d.sum == sum_of(s.kept.data, d.bytes())));
            if (!load && !many) { // from the Vita's memory
                VkDeviceSize off; Buffer& z = take(VkDeviceSize(s.width) * s.height * 4, 16, off); load_depth(mem_, s.kept, s.width, s.height, reinterpret_cast<float*>(z.p + off)); load = true;
                if (depth_format_ == VK_FORMAT_D24_UNORM_S8_UINT) for (size_t i = 0; i < size_t(s.width) * s.height; i++) { float f; std::memcpy(&f, z.p + off + i * 4, 4); u32 v = u32(double(f) * 16777215. + .5); std::memcpy(z.p + off + i * 4, &v, 4); }
                turn(c, d.im.i, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, DEPTHS);
                VkBufferImageCopy ic{}; ic.bufferOffset = off; ic.imageSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1}; ic.imageExtent = {s.width, s.height, 1}; vkCmdCopyBufferToImage(c, z.b, d.im.i, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &ic);
                turn(c, d.im.i, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, 1, DEPTHS);
            }
        }
        keep_ = s.kept.store || (load && d.newer); const u32 k = (load ? 1 : 0) | (keep_ ? 2 : 0);
        VkRenderPassBeginInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO}; VkClearValue cv[2]{}; cv[1].depthStencil = {std::clamp(s.depth, 0.f, 1.f), s.stencil};
        rp.renderPass = many ? pass_[much_][(samples_ == 2 ? 4 : 5) + k * 2 + (fed_ ? FED : 0)] : pass_[much_][(fed_ ? FED : 0) + k]; rp.framebuffer = frame(*onto, d.im); rp.renderArea.extent = {s.width, s.height}; rp.clearValueCount = 2; rp.pClearValues = cv;
        vkCmdBeginRenderPass(cmd_[1], &rp, VK_SUBPASS_CONTENTS_INLINE);
        VkViewport vp{0, 0, float(s.width), float(s.height), 0, 1}; vkCmdSetViewport(cmd_[1], 0, 1, &vp);
        if (many && s.has_color) draw_before();
    }
    void draw(const Draw& d) override {
        if (!open_ || !d.count) return;
        if (d.fp->code->reads_colour && much_ == RAW) { if (told_.insert("raw").second) problem_("a program that reads a picture of whole words while drawing on it"); return; }
        if (d.fp->code->reads_colour && !fed_ && (samples_ == 1 || each_ok_)) { wants_to_read(scene_); return; } // (it can from the next time on)
        draws_++;
        try { put(d); } catch (const std::exception& e) { if (told_.insert(e.what()).second) problem_(e.what()); }
    }
    void end() override {
        if (!open_) return;
        open_ = false; vkCmdEndRenderPass(cmd_[1]); for (int i = 0; i < 2; i++) { check(vkEndCommandBuffer(cmd_[i]), "finish"); ready_.push_back(cmd_[i]); }
        deep_->kept = keep_;
        if (keep_) { deep_->newer = true; deep_->changed = scene_n_; if (!mem_.guard(deep_->s.data, deep_->bytes())) settle(*deep_); }
        if (canvas_) { // those that would lose colours in the Vita's memory have to be read back from it
            Canvas& v = *canvas_; v.newer = true; v.changed = scene_n_; const u32 kind = v.s.format & 0xF1800000;
            if ((kind != 0 && kind != 0x01000000 && kind != 0x11000000 && kind != 0x21000000 && kind != 0x41000000 && kind != 0x80800000 && kind != 0x10800000) || !mem_.guard(v.s.data, surface_bytes(v.s))) { if (kind == 0 && !v.much && surface_bytes(v.s) <= 0x4000) follow(v); else settle(v); }
        }
        if (flush_soon_) flush();
    }
    std::string report() override { // since the last time
        const u64 now[6] = {scenes_, draws_, uploads_, settled_, waited_, making_}; auto since = [&](int i) { return (unsigned long long)(now[i] - then_[i]); };
        std::string s = fmt("%llu scenes, %llu draws, %llu textures brought in, %llu pictures sent back; waited %.1f ms for the graphics processor, and %.1f ms making programs for it", since(0), since(1), since(2), since(3), double(since(4)) / 1000, double(since(5)) / 1000);
        std::copy(now, now + 6, then_); return s;
    }
    void tell(u32 addr, u32 value) override { caught_up(); if (mem_.valid(addr, 4)) { std::atomic_thread_fence(std::memory_order_release); std::memcpy(mem_.host(addr, 4), &value, 4); } }
    void settle() override { caught_up(); }
    bool showing() const override { return showing_; }
    void show(u32 base, u32 w, u32 h, u32 pitch) override {
        auto it = canvases_.find(base); bool ok = it != canvases_.end() && it->second.newer && (it->second.s.format & 0xF1B00000) == 0 && !it->second.s.type && it->second.s.stride == pitch && it->second.s.width >= w && it->second.s.height >= h;
        if (ok) {
            std::lock_guard g(picture_lock_); Shown& p = pictures_[picture_ = (picture_ + 1) % PICTURES]; if (p.busy) { finish(p.fence); p.busy = false; keep_shown(p); } // (that many behind already: what's in it may not have been asked for yet)
            p.busy = true; p.w = w; p.h = h; p.n = ++picture_n_; const VkDeviceSize n = VkDeviceSize(w) * h * 4; if (p.to.size < n) { free(p.to); p.to = buffer(n, VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_MEMORY_PROPERTY_HOST_CACHED_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT); }
            start(p.cmd); copy_out(p.cmd, it->second.im.i, p.to.b, w, h); check(vkEndCommandBuffer(p.cmd), "finish"); ready_.push_back(p.cmd); submit(p.fence);
        }
        showing_ = ok; if (open_) flush_soon_ = true; else flush();
    }
    bool shown(std::vector<u32>& px, u32& w, u32& h) override {
        std::unique_lock g(picture_lock_, std::try_to_lock); if (!g) return false; // (it's busy with them)
        for (Shown& p : pictures_) if (p.busy && vkGetFenceStatus(dev_, p.fence) == VK_SUCCESS) { p.busy = false; vkResetFences(dev_, 1, &p.fence); if (p.n > last_n_) best_ = &p, last_n_ = p.n; }
        if (best_) { Shown& p = *best_; best_ = nullptr; keep_shown(p, true); }
        if (last_n_ <= given_ || last_.empty()) return false;
        given_ = last_n_; std::swap(px, last_); last_.clear(); w = last_w_; h = last_h_; return true;
    }
private:
    void keep_shown(Shown& p, bool anyway = false) { if (p.n < last_n_ || (p.n == last_n_ && !anyway)) return; last_n_ = p.n; fresh(p.to); last_w_ = p.w; last_h_ = p.h; last_.resize(size_t(p.w) * p.h); std::memcpy(last_.data(), p.to.p, last_.size() * 4); }
    void fresh(Buffer& b) { if (!b.coherent) { VkMappedMemoryRange r{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, nullptr, b.m, 0, VK_WHOLE_SIZE}; vkInvalidateMappedMemoryRanges(dev_, 1, &r); } }

    // What the driver made of our pipelines, so that it needn't start from nothing next time.
    void keep() {
        const u64 made = made_; size_t n = 0; if (keep_file_.empty() || !cache_ || vkGetPipelineCacheData(dev_, cache_, &n, nullptr) < 0 || !n) return;
        Bytes b(n); if (vkGetPipelineCacheData(dev_, cache_, &n, b.data()) < 0) return;
        std::string part = keep_file_ + ".part"; if (FILE* f = fopen(part.c_str(), "wb")) { bool ok = fwrite(b.data(), 1, n, f) == n; ok = !fclose(f) && ok; if (!ok || rename(part.c_str(), keep_file_.c_str())) remove(part.c_str()); }
        kept_ = made;
    }

    // ---- Setting up
    void start() {
        for (const char* n : {"libvulkan.so.1", "libvulkan.so"}) if ((lib_ = dlopen(n, RTLD_NOW | RTLD_LOCAL))) break;
        auto get = lib_ ? reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(lib_, "vkGetInstanceProcAddr")) : nullptr;
        if (!get) throw Error("there's no Vulkan on this device");
#define X(n) vk##n = reinterpret_cast<PFN_vk##n>(get(inst_, "vk" #n)); if (!vk##n) throw Error("Vulkan here lacks vk" #n);
        GLOBAL_FUNCTIONS(X)
        VkApplicationInfo ai{VK_STRUCTURE_TYPE_APPLICATION_INFO}; ai.pApplicationName = "VitaminK"; ai.apiVersion = VK_API_VERSION_1_0;
        VkInstanceCreateInfo ii{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO}; ii.pApplicationInfo = &ai;
        const char* layer = "VK_LAYER_KHRONOS_validation"; if (getenv("VITAMINK_VALIDATE")) { ii.enabledLayerCount = 1; ii.ppEnabledLayerNames = &layer; }
        const char* features = "VK_KHR_get_physical_device_properties2"; if (auto list = PFN_vkEnumerateInstanceExtensionProperties(get({}, "vkEnumerateInstanceExtensionProperties"))) { u32 k = 0; list(nullptr, &k, nullptr); std::vector<VkExtensionProperties> x(k); list(nullptr, &k, x.data()); for (auto& e : x) if (!std::strcmp(e.extensionName, features)) more_features_ = true; }
        if (more_features_) { ii.enabledExtensionCount = 1; ii.ppEnabledExtensionNames = &features; }
        check(vkCreateInstance(&ii, nullptr, &inst_), "start");
        INSTANCE_FUNCTIONS(X)
        u32 n = 0; vkEnumeratePhysicalDevices(inst_, &n, nullptr); std::vector<VkPhysicalDevice> all(n); vkEnumeratePhysicalDevices(inst_, &n, all.data());
        if (!n) throw Error("Vulkan found no graphics processor");
        VkPhysicalDeviceProperties props{}; int best = -1;
        for (auto p : all) { VkPhysicalDeviceProperties q; vkGetPhysicalDeviceProperties(p, &q); int score = q.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 3 : q.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 2 : q.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU ? 0 : 1; if (score > best) { best = score; phy_ = p; props = q; } }
        name_ = props.deviceName; ubo_align_ = std::max({VkDeviceSize(16), props.limits.minUniformBufferOffsetAlignment, props.limits.minStorageBufferOffsetAlignment}); ubo_max_ = std::min<u32>(65536, props.limits.maxUniformBufferRange); max_bias_ = props.limits.maxSamplerLodBias;
        samples_ok_ = props.limits.framebufferColorSampleCounts & props.limits.framebufferDepthSampleCounts & props.limits.framebufferStencilSampleCounts;
        far_ok_ = props.limits.sampledImageDepthSampleCounts;
        vkGetPhysicalDeviceMemoryProperties(phy_, &memory_);
        vkGetPhysicalDeviceQueueFamilyProperties(phy_, &n, nullptr); std::vector<VkQueueFamilyProperties> q(n); vkGetPhysicalDeviceQueueFamilyProperties(phy_, &n, q.data());
        u32 family = 0; while (family < n && !(q[family].queueFlags & VK_QUEUE_GRAPHICS_BIT)) family++;
        if (family == n) throw Error("Vulkan can't draw here");
        VkPhysicalDeviceFeatures have{}, want{}; vkGetPhysicalDeviceFeatures(phy_, &have); want.fillModeNonSolid = lines_ = have.fillModeNonSolid; want.largePoints = have.largePoints; want.sampleRateShading = each_ok_ = have.sampleRateShading; want.samplerAnisotropy = 0;
        float prio = 1; VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO}; qi.queueFamilyIndex = family; qi.queueCount = 1; qi.pQueuePriorities = &prio;
        VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO}; di.queueCreateInfoCount = 1; di.pQueueCreateInfos = &qi; di.pEnabledFeatures = &want;
        static const char* const once = "VK_KHR_sampler_mirror_clamp_to_edge"; u32 en = 0; vkEnumerateDeviceExtensionProperties(phy_, nullptr, &en, nullptr); std::vector<VkExtensionProperties> ex(en); vkEnumerateDeviceExtensionProperties(phy_, nullptr, &en, ex.data());
        std::vector<const char*> use; const char* order = nullptr;
        for (auto& x : ex) { if (!std::strcmp(x.extensionName, once)) mirror_once_ = true; for (const char* n : {"VK_EXT_rasterization_order_attachment_access", "VK_ARM_rasterization_order_attachment_access"}) if (!order && !std::strcmp(x.extensionName, n)) order = n; }
        if (mirror_once_) use.push_back(once);
        struct Order { VkStructureType kind = VkStructureType(1000342000); void* next = nullptr; VkBool32 colour = 0, depth = 0, stencil = 0; } ask; // (both names are for the same thing)
        if (auto more = PFN_vkGetPhysicalDeviceFeatures2(get(inst_, "vkGetPhysicalDeviceFeatures2KHR")); order && more_features_ && more && !getenv("VITAMINK_UNORDERED")) { VkPhysicalDeviceFeatures2 f{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2}; f.pNext = &ask; more(phy_, &f); if (ask.colour) { ordered_ = true; ask.depth = ask.stencil = 0; ask.next = nullptr; use.push_back(order); di.pNext = &ask; } }
        di.enabledExtensionCount = u32(use.size()); di.ppEnabledExtensionNames = use.data();
        check(vkCreateDevice(phy_, &di, nullptr, &dev_), "open the graphics processor");
#undef X
#define X(n) vk##n = reinterpret_cast<PFN_vk##n>(vkGetDeviceProcAddr(dev_, "vk" #n)); if (!vk##n) throw Error("Vulkan here lacks vk" #n);
        DEVICE_FUNCTIONS(X)
#undef X
        vkGetDeviceQueue(dev_, family, 0, &queue_);
        VkCommandPoolCreateInfo ci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO}; ci.queueFamilyIndex = family; VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO}; ci.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
        for (Batch& b : batches_) { check(vkCreateCommandPool(dev_, &ci, nullptr, &b.pool), "make a command pool"); check(vkCreateFence(dev_, &fi, nullptr, &b.fence), "make a fence"); }
        ci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT; check(vkCreateCommandPool(dev_, &ci, nullptr, &pool_), "make a command pool"); VkCommandBufferAllocateInfo ca{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO}; ca.commandPool = pool_; ca.commandBufferCount = 1;
        for (Shown& x : pictures_) { check(vkAllocateCommandBuffers(dev_, &ca, &x.cmd), "make commands"); check(vkCreateFence(dev_, &fi, nullptr, &x.fence), "make a fence"); }
        for (VkFormat f : {VK_FORMAT_D32_SFLOAT_S8_UINT, VK_FORMAT_D24_UNORM_S8_UINT}) { VkFormatProperties p; vkGetPhysicalDeviceFormatProperties(phy_, f, &p); if (p.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) { depth_format_ = f; break; } }

        { VkFormatProperties p; vkGetPhysicalDeviceFormatProperties(phy_, FORMAT[2], &p); filters32_ = p.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT; vkGetPhysicalDeviceFormatProperties(phy_, FORMAT[3], &p); filters1_ = p.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT; vkGetPhysicalDeviceFormatProperties(phy_, FORMAT[2], &p); blends32_ = p.optimalTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT; }
        for (u32 d : {0u, 1u, 2u, RAW}) make_passes(d);
        VkDescriptorSetLayoutBinding lb[spirv::BINDINGS];
        lb[0] = {0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1, VK_SHADER_STAGE_VERTEX_BIT, nullptr}; lb[1] = {1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
        for (u32 i = 0; i < spirv::TEXTURES; i++) lb[2 + i] = {2 + i, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
        for (u32 i = 0; i < spirv::TEXTURES; i++) lb[spirv::VERTEX_TEXTURES + i] = {spirv::VERTEX_TEXTURES + i, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_VERTEX_BIT, nullptr};
        for (u32 i : {spirv::VERTEX_MEMORY, spirv::FRAGMENT_MEMORY}) lb[i] = {i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC, 1, VkShaderStageFlags(i == spirv::VERTEX_MEMORY ? VK_SHADER_STAGE_VERTEX_BIT : VK_SHADER_STAGE_FRAGMENT_BIT), nullptr};
        lb[spirv::PICTURE] = {spirv::PICTURE, VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
        VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO}; li.bindingCount = spirv::BINDINGS; li.pBindings = lb; check(vkCreateDescriptorSetLayout(dev_, &li, nullptr, &set_layout_), "make a layout");
        VkPushConstantRange pr{VK_SHADER_STAGE_VERTEX_BIT, 0, 32}; VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO}; pl.setLayoutCount = 1; pl.pSetLayouts = &set_layout_; pl.pushConstantRangeCount = 1; pl.pPushConstantRanges = &pr;
        check(vkCreatePipelineLayout(dev_, &pl, nullptr, &layout_), "make a layout");
        { // what the driver made last time. It looks at whether it's for this device and this driver, and starts again if not.
            Bytes b; if (!keep_file_.empty()) if (FILE* f = fopen(keep_file_.c_str(), "rb")) { fseek(f, 0, SEEK_END); long n = ftell(f); if (n > 0 && n < 64 << 20) { b.resize(size_t(n)); rewind(f); if (fread(b.data(), 1, b.size(), f) != b.size()) b.clear(); } fclose(f); }
            VkPipelineCacheCreateInfo pc{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO}; pc.initialDataSize = b.size(); pc.pInitialData = b.data(); if (vkCreatePipelineCache(dev_, &pc, nullptr, &cache_) < 0) { pc.initialDataSize = 0; if (vkCreatePipelineCache(dev_, &pc, nullptr, &cache_) < 0) cache_ = {}; }
        }
        for (u32 i = 0, n = u32(std::clamp(int(std::thread::hardware_concurrency()) - 3, 1, 6)); i < n; i++) hands_.emplace_back([this, i] { hand(i); });
        mem_.watch(); mem_.on_guarded = [this](u32 at, u32 n) { try { look(at, n); } catch (const std::exception& e) { if (told_.insert(e.what()).second) problem_(e.what()); } }; mem_.on_release = [this](u32 at, u32 n) { forget(at, n); };
    }
    void make_passes(u32 much) {
        VkAttachmentDescription at[2]{};
        at[0] = {0, FORMAT[much], VK_SAMPLE_COUNT_1_BIT, VK_ATTACHMENT_LOAD_OP_LOAD, VK_ATTACHMENT_STORE_OP_STORE, VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_DONT_CARE, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        at[1] = {0, depth_format_, VK_SAMPLE_COUNT_1_BIT, VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_DONT_CARE, VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_DONT_CARE, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
        VkAttachmentReference cr{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL}, dr{1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
        VkSubpassDescription sp{}; sp.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS; sp.colorAttachmentCount = 1; sp.pColorAttachments = &cr; sp.pDepthStencilAttachment = &dr;
        const VkPipelineStageFlags depth = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
        VkSubpassDependency dep[2] = {
            {VK_SUBPASS_EXTERNAL, 0, depth | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, depth | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, 0},
            {0, VK_SUBPASS_EXTERNAL, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | depth, VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_SHADER_READ_BIT, 0}};
        VkRenderPassCreateInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO}; rp.attachmentCount = 2; rp.pAttachments = at; rp.subpassCount = 1; rp.pSubpasses = &sp; rp.dependencyCount = 2; rp.pDependencies = dep;
        for (u32 k = 0; k < 4; k++) { // bit 0: start with distances from before; bit 1: keep them afterwards. Pipelines work with any of the four.
            if (k & 1) { at[1].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD; at[1].initialLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL; } else { at[1].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR; at[1].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED; }
            at[1].storeOp = k & 2 ? VK_ATTACHMENT_STORE_OP_STORE : VK_ATTACHMENT_STORE_OP_DONT_CARE; 
            check(vkCreateRenderPass(dev_, &rp, nullptr, &pass_[much][k]), "make a render pass");
        }
        { // The same four again, for scenes whose programs look at the picture they're drawing on
            VkAttachmentReference c2{0, VK_IMAGE_LAYOUT_GENERAL}; VkSubpassDescription s2 = sp; s2.pColorAttachments = s2.pInputAttachments = &c2; s2.inputAttachmentCount = 1; if (ordered_) s2.flags = 0x10; // RASTERIZATION_ORDER_ATTACHMENT_COLOR_ACCESS
            VkSubpassDependency d2[3] = {dep[0], dep[1], {0, 0, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_INPUT_ATTACHMENT_READ_BIT, VK_DEPENDENCY_BY_REGION_BIT}}; d2[0].dstStageMask |= VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT; d2[0].dstAccessMask |= VK_ACCESS_INPUT_ATTACHMENT_READ_BIT;
            VkRenderPassCreateInfo r2 = rp; r2.pSubpasses = &s2; r2.dependencyCount = 3; r2.pDependencies = d2;
            for (u32 k = 0; k < 4; k++) {
                at[1].loadOp = k & 1 ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_CLEAR; at[1].initialLayout = k & 1 ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED; at[1].storeOp = k & 2 ? VK_ATTACHMENT_STORE_OP_STORE : VK_ATTACHMENT_STORE_OP_DONT_CARE;
                check(vkCreateRenderPass(dev_, &r2, nullptr, &pass_[much][FED + k]), "make a render pass");
            }
        }
        // With smoothed edges: drawn on a picture with several samples in each pixel, which are averaged at the end.
        for (u32 k = 0; k < 2; k++) if (much < 2 && samples_ok_ & (2u << k)) {
            VkAttachmentDescription ms[3] = {at[0], at[1], at[0]}; ms[0].samples = ms[1].samples = VkSampleCountFlagBits(2u << k);
            ms[0].loadOp = ms[2].loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE; ms[0].storeOp = ms[1].storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE; ms[0].initialLayout = ms[1].initialLayout = ms[2].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            ms[0].finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL; ms[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL; ms[1].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
            VkAttachmentReference rr{2, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL}; VkSubpassDescription s2 = sp; s2.pResolveAttachments = &rr; VkRenderPassCreateInfo r2 = rp; r2.attachmentCount = 3; r2.pAttachments = ms; r2.pSubpasses = &s2;
            VkAttachmentReference c2{0, VK_IMAGE_LAYOUT_GENERAL}; VkSubpassDescription s3 = s2; s3.pColorAttachments = s3.pInputAttachments = &c2; s3.inputAttachmentCount = 1; if (ordered_) s3.flags = 0x10; // and again for those that look at it
            VkSubpassDependency d3[3] = {dep[0], dep[1], {0, 0, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_INPUT_ATTACHMENT_READ_BIT, VK_DEPENDENCY_BY_REGION_BIT}}; d3[0].dstStageMask |= VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT; d3[0].dstAccessMask |= VK_ACCESS_INPUT_ATTACHMENT_READ_BIT;
            VkRenderPassCreateInfo r3 = r2; r3.pSubpasses = &s3; r3.dependencyCount = 3; r3.pDependencies = d3;
            for (u32 j = 0; j < 4; j++) { // the same two bits as before
                ms[1].loadOp = j & 1 ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_CLEAR; ms[1].initialLayout = j & 1 ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED; ms[1].storeOp = j & 2 ? VK_ATTACHMENT_STORE_OP_STORE : VK_ATTACHMENT_STORE_OP_DONT_CARE;
                check(vkCreateRenderPass(dev_, &r2, nullptr, &pass_[much][4 + k + j * 2]), "make a render pass"); if (each_ok_) check(vkCreateRenderPass(dev_, &r3, nullptr, &pass_[much][FED + 4 + k + j * 2]), "make a render pass");
            }
        }
    }
    void stop() {
        { std::lock_guard g(work_lock_); quit_ = true; } work_more_.notify_all(); for (auto& t : hands_) t.join(); hands_.clear();
        if (dev_) {
            if (mem_.on_guarded) { open_ = false; try { for (auto& [k, c] : canvases_) settle(c); for (auto& [k, d] : deeps_) settle(d); } catch (const std::exception&) {} mem_.on_guarded = {}; mem_.on_release = {}; }
            vkDeviceWaitIdle(dev_);
            for (auto& [k, c] : canvases_) drop(c);
            for (Canvas& c : idle_) drop(c);
            for (auto& [k, d] : deeps_) drop(d);
            for (auto& [k, x] : roughs_) { discard(x.smooth); discard(x.before); }
            for (auto& [k, t] : textures_) discard(t.im);
            for (Batch& b : batches_) { for (auto& f : b.rubbish) f(); b.rubbish.clear(); for (auto& c : b.chunks) free(c); for (auto p : b.pools) vkDestroyDescriptorPool(dev_, p, nullptr); if (b.fence) vkDestroyFence(dev_, b.fence, nullptr); if (b.pool) vkDestroyCommandPool(dev_, b.pool, nullptr); }
            for (auto& [k, f] : frames_) vkDestroyFramebuffer(dev_, f, nullptr);
            for (Shown& p : pictures_) { free(p.to); if (p.fence) vkDestroyFence(dev_, p.fence, nullptr); }
            free(back_);
            for (auto& a : copy_) for (auto p : a) if (p) vkDestroyPipeline(dev_, p, nullptr);
            for (auto p : far_) if (p) vkDestroyPipeline(dev_, p, nullptr);
            for (auto& [k, p] : fill_passes_) vkDestroyRenderPass(dev_, p, nullptr);
            if (relay_.b) free(relay_);
            for (auto p : split_) if (p) vkDestroyPipeline(dev_, p, nullptr);
            if (plain_) vkDestroySampler(dev_, plain_, nullptr);
            store(); if (kept_ != made_) keep();
            if (cache_) vkDestroyPipelineCache(dev_, cache_, nullptr);
            for (auto& [k, w] : works_) if (w.p) vkDestroyPipeline(dev_, w.p, nullptr);
            for (auto& [k, m] : modules_) if (m.m) vkDestroyShaderModule(dev_, m.m, nullptr);
            for (auto& [k, s] : samplers_) vkDestroySampler(dev_, s, nullptr);
            if (layout_) vkDestroyPipelineLayout(dev_, layout_, nullptr);
            if (set_layout_) vkDestroyDescriptorSetLayout(dev_, set_layout_, nullptr);
            for (auto& a : pass_) for (auto p : a) if (p) vkDestroyRenderPass(dev_, p, nullptr);
            if (pool_) vkDestroyCommandPool(dev_, pool_, nullptr);
            vkDestroyDevice(dev_, nullptr);
        }
        if (inst_ && vkDestroyInstance) vkDestroyInstance(inst_, nullptr);
        // (the library stays loaded: drivers often don't like being unloaded)
    }

    // ---- Memory
    u32 kind(u32 bits, VkMemoryPropertyFlags want, VkMemoryPropertyFlags must) const {
        for (auto f : {want | must, must}) for (u32 i = 0; i < memory_.memoryTypeCount; i++) if (bits >> i & 1 && (memory_.memoryTypes[i].propertyFlags & f) == f) return i;
        throw Error("Vulkan has no memory of the kind we need");
    }
    Buffer buffer(VkDeviceSize n, VkBufferUsageFlags use, VkMemoryPropertyFlags want, VkMemoryPropertyFlags must) {
        Buffer b; b.size = n; VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO}; bi.size = n; bi.usage = use; check(vkCreateBuffer(dev_, &bi, nullptr, &b.b), "make a buffer");
        VkMemoryRequirements r; vkGetBufferMemoryRequirements(dev_, b.b, &r); VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO}; ai.allocationSize = r.size; ai.memoryTypeIndex = kind(r.memoryTypeBits, want, must);
        b.coherent = memory_.memoryTypes[ai.memoryTypeIndex].propertyFlags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        check(vkAllocateMemory(dev_, &ai, nullptr, &b.m), "find memory"); check(vkBindBufferMemory(dev_, b.b, b.m, 0), "find memory"); void* p; check(vkMapMemory(dev_, b.m, 0, VK_WHOLE_SIZE, 0, &p), "reach its memory"); b.p = static_cast<u8*>(p); return b;
    }
    Image image(u32 w, u32 h, VkFormat f, VkImageUsageFlags use, VkImageAspectFlags aspect, u32 layers, u32 mips = 1, u32 samples = 1, const char* order = nullptr) {
        Image i; VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO}; ii.flags = layers == 6 ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0; ii.imageType = VK_IMAGE_TYPE_2D; ii.format = f; ii.extent = {w, h, 1}; ii.mipLevels = mips; ii.arrayLayers = layers; ii.samples = VkSampleCountFlagBits(samples); ii.usage = use;
        check(vkCreateImage(dev_, &ii, nullptr, &i.i), "make an image"); VkMemoryRequirements r; vkGetImageMemoryRequirements(dev_, i.i, &r);
        VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO}; ai.allocationSize = r.size; ai.memoryTypeIndex = kind(r.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0);
        check(vkAllocateMemory(dev_, &ai, nullptr, &i.m), "find memory"); check(vkBindImageMemory(dev_, i.i, i.m, 0), "find memory");
        VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO}; vi.image = i.i; vi.viewType = layers == 6 ? VK_IMAGE_VIEW_TYPE_CUBE : VK_IMAGE_VIEW_TYPE_2D; vi.format = f; vi.subresourceRange = {aspect, 0, mips, 0, layers}; auto from = [&](u32 k) { return !order ? VK_COMPONENT_SWIZZLE_IDENTITY : order[k] == '0' ? VK_COMPONENT_SWIZZLE_ZERO : order[k] == '1' ? VK_COMPONENT_SWIZZLE_ONE : VK_COMPONENT_SWIZZLE_R; }; vi.components = {from(0), from(1), from(2), from(3)};
        check(vkCreateImageView(dev_, &vi, nullptr, &i.v), "make an image");
        return i;
    }
    void free(Buffer& b) { if (b.b) vkDestroyBuffer(dev_, b.b, nullptr); if (b.m) vkFreeMemory(dev_, b.m, nullptr); b = {}; }
    void free(Image& i) { if (i.v) vkDestroyImageView(dev_, i.v, nullptr); if (i.i) vkDestroyImage(dev_, i.i, nullptr); if (i.m) vkFreeMemory(dev_, i.m, nullptr); i = {}; }
    // Space for this scene's vertices, uniforms and pictures
    Buffer& take(VkDeviceSize n, VkDeviceSize align, VkDeviceSize& off) {
        Batch& bt = batch(); auto& chunks_ = bt.chunks; for (;; bt.chunk++) {
            if (bt.chunk == chunks_.size()) chunks_.push_back(buffer(std::max(n, CHUNK), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, 0, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT));
            Buffer& c = chunks_[bt.chunk]; off = (c.used + align - 1) / align * align;
            if (off + n <= c.size) { c.used = off + n; return c; }
        }
    }
    // From one use to another. Whatever used it before finishes first.
    void turn(VkCommandBuffer c, VkImage i, VkImageLayout from, VkImageLayout to, u32 layers = 1, VkImageAspectFlags aspect = VK_IMAGE_ASPECT_COLOR_BIT) {
        VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER}; b.oldLayout = from; b.newLayout = to; b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED; b.image = i; b.subresourceRange = {aspect, 0, VK_REMAINING_MIP_LEVELS, 0, layers};
        const VkPipelineStageFlags tests = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT, shaders = VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, out = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT; const VkAccessFlags drew = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, sank = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        VkPipelineStageFlags a = 0, z = 0;
        switch (from) { case VK_IMAGE_LAYOUT_UNDEFINED: a = shaders | VK_PIPELINE_STAGE_TRANSFER_BIT | (aspect == VK_IMAGE_ASPECT_COLOR_BIT ? VkPipelineStageFlags(out) : tests); break; case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL: a = shaders | out; b.srcAccessMask = drew; break;
        case VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL: a = VK_PIPELINE_STAGE_TRANSFER_BIT; b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; break; case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL: a = VK_PIPELINE_STAGE_TRANSFER_BIT; break;
        case VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL: a = out; b.srcAccessMask = drew; break; case VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL: a = tests; b.srcAccessMask = sank; break; default: a = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT; }
        switch (to) { case VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL: z = VK_PIPELINE_STAGE_TRANSFER_BIT; b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; break; case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL: z = VK_PIPELINE_STAGE_TRANSFER_BIT; b.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT; break;
        case VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL: z = out; b.dstAccessMask = drew | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT; break; case VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL: z = tests; b.dstAccessMask = sank | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT; break;
        case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL: z = from == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL ? shaders : VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT; b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT; break; default: z = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT; b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT; }
        vkCmdPipelineBarrier(c, a, z, 0, 0, nullptr, 0, nullptr, 1, &b);
    }
    void copy(VkCommandBuffer c, VkImage a, VkImage b, u32 w, u32 h) { VkImageCopy r{}; r.srcSubresource = r.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}; r.extent = {w, h, 1}; vkCmdCopyImage(c, a, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, b, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &r); }
    void copy_out(VkCommandBuffer c, VkImage i, VkBuffer to, u32 w, u32 h) { // for us to read
        turn(c, i, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL); VkBufferImageCopy r{}; r.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}; r.imageExtent = {w, h, 1}; vkCmdCopyImageToBuffer(c, i, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, to, 1, &r);
        VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT}; vkCmdPipelineBarrier(c, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr); turn(c, i, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    }
    void copy_in(VkBuffer b, VkDeviceSize off, VkImage i, u32 w, u32 h, u32 layers, u32 mip = 0) {
        VkBufferImageCopy c{}; c.bufferOffset = off; c.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, mip, 0, layers}; c.imageExtent = {w, h, 1};
        vkCmdCopyBufferToImage(cmd_[0], b, i, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
    }
    VkRenderPass pass_for(u32 samples) const { return pass_[much_][(samples > 1 ? samples == 2 ? 4 : 5 : 0) + (fed_ ? FED : 0)]; }
    // Starts a picture with smoothed edges from what was there before: that has to be drawn, not copied.
    void draw_before() {
        VkPipeline& p = copy_[much_][(samples_ == 4) + (fed_ ? 2 : 0)]; if (!p) p = fill_pipeline(COPY_FRAGMENT, sizeof COPY_FRAGMENT, samples_, pass_for(samples_));
        fill(cmd_[1], p, rough(scene_.width, scene_.height).before.v, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, scene_.width, scene_.height);
    }
    // One triangle over everything, coloured from another picture
    VkPipeline fill_pipeline(const u32* fragment, size_t bytes, u32 samples, VkRenderPass pass, const VkSpecializationInfo* sp = nullptr) {
        VkShaderModule m[2]{}; const std::pair<const u32*, size_t> code[2] = {{COPY_VERTEX, sizeof COPY_VERTEX}, {fragment, bytes}}; VkPipelineShaderStageCreateInfo st[2]{};
        for (u32 i = 0; i < 2; i++) { VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO}; mi.codeSize = code[i].second; mi.pCode = code[i].first; check(vkCreateShaderModule(dev_, &mi, nullptr, &m[i]), "take a shader"); st[i] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, i ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_VERTEX_BIT, m[i], "main", i ? sp : nullptr}; }
        VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO}; VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO}; ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkPipelineViewportStateCreateInfo vs{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO}; vs.viewportCount = vs.scissorCount = 1; VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO}; rs.lineWidth = 1;
        VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO}; ms.rasterizationSamples = VkSampleCountFlagBits(samples); VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
        VkPipelineColorBlendAttachmentState ba{}; ba.colorWriteMask = 15; VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO}; cb.attachmentCount = 1; cb.pAttachments = &ba;
        static const VkDynamicState dy[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR}; VkPipelineDynamicStateCreateInfo dc{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO}; dc.dynamicStateCount = 2; dc.pDynamicStates = dy;
        VkGraphicsPipelineCreateInfo gi{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO}; gi.stageCount = 2; gi.pStages = st; gi.pVertexInputState = &vi; gi.pInputAssemblyState = &ia; gi.pViewportState = &vs; gi.pRasterizationState = &rs; gi.pMultisampleState = &ms; gi.pDepthStencilState = &ds; gi.pColorBlendState = &cb; gi.pDynamicState = &dc; gi.layout = layout_; gi.renderPass = pass;
        VkPipeline p{}; VkResult r = vkCreateGraphicsPipelines(dev_, cache_, 1, &gi, nullptr, &p); for (auto x : m) vkDestroyShaderModule(dev_, x, nullptr); check(r, "make a pipeline"); return p;
    }
    void fill(VkCommandBuffer c, VkPipeline p, VkImageView v, VkImageLayout layout, u32 w0, u32 h0) {
        if (!plain_) { VkSamplerCreateInfo i{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO}; i.addressModeU = i.addressModeV = i.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE; check(vkCreateSampler(dev_, &i, nullptr, &plain_), "make a sampler"); }
        VkDescriptorSet s = new_set(); VkDescriptorImageInfo ii{plain_, v, layout}; VkDeviceSize off; Buffer& b = take(16, ubo_align_, off); std::vector<VkWriteDescriptorSet> w; VkDescriptorBufferInfo bi{b.b, 0, 16};
        for (u32 i : {0u, 1u, 2u, spirv::VERTEX_MEMORY, spirv::FRAGMENT_MEMORY}) { VkWriteDescriptorSet x{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}; x.dstSet = s; x.dstBinding = i; x.descriptorCount = 1; x.descriptorType = i == 2 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : i < 2 ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC; x.pImageInfo = &ii; x.pBufferInfo = &bi; w.push_back(x); }
        vkUpdateDescriptorSets(dev_, u32(w.size()), w.data(), 0, nullptr); u32 dyn[4] = {u32(off), u32(off), u32(off), u32(off)}; VkRect2D all{{0, 0}, {w0, h0}};
        vkCmdBindPipeline(c, VK_PIPELINE_BIND_POINT_GRAPHICS, p); vkCmdBindDescriptorSets(c, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 1, &s, 4, dyn); vkCmdSetScissor(c, 0, 1, &all); vkCmdDraw(c, 3, 1, 0, 0);
    }
    // ---- Sending work off. Three lots can be on their way at once, each with its own memory for what goes with it.
    Batch& batch() { return batches_[now_]; }
    void start(VkCommandBuffer c) { VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO}; bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT; check(vkBeginCommandBuffer(c, &bi), "begin"); }
    VkCommandBuffer command() {
        Batch& b = batch(); if (b.used == b.cmds.size()) { VkCommandBuffer c; VkCommandBufferAllocateInfo ca{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO}; ca.commandPool = b.pool; ca.commandBufferCount = 1; check(vkAllocateCommandBuffers(dev_, &ca, &c), "make commands"); b.cmds.push_back(c); }
        VkCommandBuffer c = b.cmds[b.used++]; start(c); return c;
    }
    void submit(VkFence f) {
        if (ready_.empty() && !f) return;
        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO}; si.commandBufferCount = u32(ready_.size()); si.pCommandBuffers = ready_.data(); check(vkQueueSubmit(queue_, 1, &si, f), "draw"); ready_.clear();
    }
    void finish(VkFence f) { const auto from = std::chrono::steady_clock::now(); struct T { std::atomic<u64>& t; std::chrono::steady_clock::time_point f; ~T() { t += u64(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - f).count()); } } t{waited_, from}; check(vkWaitForFences(dev_, 1, &f, VK_TRUE, 60000000000ull) == VK_TIMEOUT ? VK_ERROR_DEVICE_LOST : VK_SUCCESS, "finish drawing"); vkResetFences(dev_, 1, &f); }
    void flush() {
        flush_soon_ = false; Batch& b = batch(); if (!b.used) return;
        if (scene_n_ > last_made_ + 300 && last_made_ > last_stored_) { last_stored_ = last_made_; { std::lock_guard g(work_lock_); store_soon_ = true; } work_more_.notify_all(); } // when it's been quiet for a while
        submit(b.fence); b.busy = true; for (Batch& o : batches_) if (o.busy && !o.after.empty() && vkGetFenceStatus(dev_, o.fence) == VK_SUCCESS) followed(o);
        now_ = (now_ + 1) % BATCHES; Batch& n = batch(); if (n.busy) finish(n.fence);
        n.busy = false; clean(n);
    }
    void clean(Batch& b) {
        followed(b);
        for (auto& f : b.rubbish) f();
        b.rubbish.clear(); vkResetCommandPool(dev_, b.pool, 0); b.used = 0; b.scenes = 0; for (auto p : b.pools) vkResetDescriptorPool(dev_, p, 0);
        b.pool_i = 0; for (Buffer& c : b.chunks) c.used = 0;
        if (b.chunks.size() > 12) { for (size_t i = 12; i < b.chunks.size(); i++) free(b.chunks[i]); b.chunks.resize(12); }
        b.chunk = 0;
    }
    // Something to be done now, after all that's been drawn so far, and waited for. A scene that's still being put together comes after it.
    template <class F> void at_once(F f) { VkCommandBuffer c = command(); f(c); check(vkEndCommandBuffer(c), "finish"); ready_.push_back(c); submit(VK_NULL_HANDLE); check(vkQueueWaitIdle(queue_), "finish drawing"); }
    void discard(Image& i) { // once nothing's using it
        for (auto f = frames_.begin(); f != frames_.end();) if (i.v && (f->first[0] == u64(i.v) || f->first[1] == u64(i.v))) { batch().rubbish.push_back([this, x = f->second] { vkDestroyFramebuffer(dev_, x, nullptr); }); f = frames_.erase(f); } else ++f;
        batch().rubbish.push_back([this, x = i]() mutable { free(x); }); i = {};
    }
    void discard(std::map<u32, VkImageView>& views) { for (auto& [k, v] : views) batch().rubbish.push_back([this, x = v] { vkDestroyImageView(dev_, x, nullptr); }); views.clear(); }

    // ---- Pictures and distances that live in the graphics processor
    static constexpr VkImageAspectFlags DEPTHS = VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
    u32 across() const { return samples_ == 4 ? 2 : 1; } u32 down() const { return samples_ > 1 ? 2 : 1; } // dots for each pixel
    u64 sum_of(u32 at, u32 n) const { return mem_.valid(at, n) ? hash(mem_.base() + at, n) | 1 : 0; }
    static bool meet(u32 a, u32 n, u32 b, u32 m) { return a < u64(b) + m && b < u64(a) + n; }
    static bool same(const Surface& a, const Surface& b) { return a.data == b.data && a.format == b.format && a.type == b.type && a.width == b.width && a.height == b.height && a.stride == b.stride; }
    static bool same(const DepthSurface& a, const DepthSurface& b) { return a.data == b.data && a.format == b.format && a.stride == b.stride && a.tiled == b.tiled; }
    Canvas& canvas(const Surface& s, u32 much) {
        Canvas& c = canvases_[s.data]; c.used = scene_n_;
        if (!c.im.i) for (auto i = idle_.begin(); i != idle_.end(); ++i) if (i->much == much && i->s.width == s.width && i->s.height == s.height) { c = std::move(*i); idle_.erase(i); c.s = s; c.used = scene_n_; c.newer = false; c.sum = 0; c.again = true; return c; }
        if (!c.im.i) { c.s = s; c.much = much; c.im = image(s.width, s.height, FORMAT[much], VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_IMAGE_ASPECT_COLOR_BIT, 1); }
        return c;
    }
    Deep& deep(const DepthSurface& s, u32 w, u32 h) { // no address: only for the one scene
        Deep& d = deeps_[{s.data, w, h, samples_}]; d.used = scene_n_;
        if (!d.im.i) { d.w = w; d.h = h; d.samples = samples_; d.im = image(w, h, depth_format_, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | (samples_ == 1 ? VK_IMAGE_USAGE_TRANSFER_DST_BIT : 0) | (far_ok_ & samples_ ? VK_IMAGE_USAGE_SAMPLED_BIT : 0), DEPTHS, 1, 1, samples_);
            if (far_ok_ & samples_) { VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO}; vi.image = d.im.i; vi.viewType = VK_IMAGE_VIEW_TYPE_2D; vi.format = depth_format_; vi.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1}; check(vkCreateImageView(dev_, &vi, nullptr, &d.only), "make an image"); } }
        d.s = s; return d;
    }
    Rough& rough(u32 w, u32 h) {
        Rough& r = roughs_[{w, h, samples_, much_}]; r.used = scene_n_;
        if (!r.smooth.i) { r.smooth = image(w, h, FORMAT[much_], VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1, samples_); r.before = image(w, h, FORMAT[much_], VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_IMAGE_ASPECT_COLOR_BIT, 1); }
        return r;
    }
    Image& blank(u32 w, u32 h) { Rough& r = roughs_[{w, h, 1, 0}]; r.used = scene_n_; if (!r.before.i) r.before = image(w, h, FORMAT[0], VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, VK_IMAGE_ASPECT_COLOR_BIT, 1); return r.before; }
    VkFramebuffer frame(const Image& onto, const Image& depth) {
        VkFramebuffer& f = frames_[{u64(onto.v), u64(depth.v), u64(fed_)}]; if (f) return f;
        const bool many = samples_ > 1; VkImageView v[3] = {many ? rough(scene_.width, scene_.height).smooth.v : onto.v, depth.v, onto.v}; VkFramebufferCreateInfo fi{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO}; fi.renderPass = pass_for(samples_); fi.attachmentCount = many ? 3 : 2; fi.pAttachments = v; fi.width = scene_.width; fi.height = scene_.height; fi.layers = 1;
        check(vkCreateFramebuffer(dev_, &fi, nullptr, &f), "make a framebuffer"); return f;
    }
    // Puts a picture in the Vita's memory, where something's about to look at it.
    // Pictures too small for a guard: they go to the Vita's memory by themselves, once they've been drawn. Programs that read one (how
    // bright it all is, say) do so a frame or two later, so nobody has to wait; those that ask whether it's finished do.
    void follow(Canvas& c) {
        const u32 w = c.s.width, h = c.s.height; VkDeviceSize off; Buffer& to = take(VkDeviceSize(w) * h * 4, 16, off); VkCommandBuffer b = command();
        turn(b, c.im.i, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL); VkBufferImageCopy r{}; r.bufferOffset = off; r.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}; r.imageExtent = {w, h, 1}; vkCmdCopyImageToBuffer(b, c.im.i, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, to.b, 1, &r);
        VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT}; vkCmdPipelineBarrier(b, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr); turn(b, c.im.i, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        check(vkEndCommandBuffer(b), "finish"); ready_.push_back(b); followers_++;
        batch().after.push_back([this, s = c.s, much = c.much, from = to.p + off, n = c.changed] {
            followers_--; const u32 size = surface_bytes(s); auto it = canvases_.find(s.data); if (it == canvases_.end() || !same(it->second.s, s) || !mem_.valid(s.data, size)) return;
            store_surface(mem_, s, much, from); if (Canvas& c = it->second; c.newer && c.changed == n) { c.newer = false; c.sum = sum_of(s.data, size); } });
    }
    void caught_up() { if (!followers_) return; at_once([](VkCommandBuffer) {}); for (Batch& b : batches_) followed(b); }
    void followed(Batch& b) { auto list = std::move(b.after); b.after.clear(); for (auto& f : list) f(); }
    void settle(Canvas& c) {
        if (!c.newer) return;
        c.newer = false; mem_.unguard(c.s.data); const VkDeviceSize n = VkDeviceSize(c.s.width) * c.s.height * PIXEL[c.much]; if (back_.size < n) { free(back_); back_ = buffer(n, VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_MEMORY_PROPERTY_HOST_CACHED_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT); }
        at_once([&](VkCommandBuffer b) { copy_out(b, c.im.i, back_.b, c.s.width, c.s.height); }); fresh(back_); if (!mem_.valid(c.s.data, surface_bytes(c.s))) return;
        store_surface(mem_, c.s, c.much, back_.p); c.sum = sum_of(c.s.data, surface_bytes(c.s)); settled_++;
    }
    void settle(Deep& d) {
        if (!d.newer) return;
        d.newer = false; mem_.unguard(d.s.data); if (!d.only || !mem_.valid(d.s.data, d.bytes())) return;
        const u32 w = d.w * d.across(), h = d.h * d.down(); const VkDeviceSize n = VkDeviceSize(w) * h * 4; if (back_.size < n) { free(back_); back_ = buffer(n, VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_MEMORY_PROPERTY_HOST_CACHED_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT); }
        at_once([&](VkCommandBuffer b) { copy_out(b, far(d, w, h, b).im.i, back_.b, w, h); }); fresh(back_); store_depth(mem_, d.s, w, h, reinterpret_cast<const float*>(back_.p)); d.sum = sum_of(d.s.data, d.bytes()); settled_++;
    }
    void drop(Canvas& c) { if (c.newer) mem_.unguard(c.s.data); discard(c.views); discard(c.im); for (auto& [k, x] : c.cuts) { discard(x.views); if (x.fb) batch().rubbish.push_back([this, f = x.fb] { vkDestroyFramebuffer(dev_, f, nullptr); }); discard(x.im); } c.cuts.clear(); }
    void drop(Deep& d) { if (d.newer) mem_.unguard(d.s.data); if (d.only) batch().rubbish.push_back([this, x = d.only] { vkDestroyImageView(dev_, x, nullptr); }); for (auto& [k, f] : d.fars) { discard(f.views); batch().rubbish.push_back([this, x = f.fb] { vkDestroyFramebuffer(dev_, x, nullptr); }); discard(f.im); } d.only = {}; d.fars.clear(); discard(d.im); }
    // Whatever's within this memory goes to where it belongs
    void look(u32 at, u32 n) { for (auto& [k, c] : canvases_) if (c.newer && meet(at, n, c.s.data, surface_bytes(c.s))) settle(c); for (auto& [k, d] : deeps_) if (d.newer && meet(at, n, d.s.data, d.bytes())) settle(d); }
    // Pictures in rows, whose dots are kept just as the Vita has them. If one's drawn where another was, what was there needn't go by way of the
    // Vita's memory. (Whatever the new one doesn't cover is given up.)
    static bool plain_bytes(const Surface& s, u32 much) { return !(s.type >> 26) && !(s.format & 0xF1B00000 & ~(much == RAW ? 0x11000000u : 0u)) && (!much || much == RAW); }
    void pass_on(Canvas& c, const Surface& s) {
        const u32 n = surface_bytes(c.s), px = surface_pixel(s.format), most = n / (s.stride * px); if (relay_.size < n) { if (relay_.b) batch().rubbish.push_back([this, x = relay_]() mutable { free(x); }); relay_ = buffer(n, VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0); }
        VkBufferImageCopy r{}; r.bufferRowLength = c.s.stride; r.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}; r.imageExtent = {c.s.width, c.s.height, 1}; VkCommandBuffer b = cmd_[0];
        VkMemoryBarrier m{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_TRANSFER_WRITE_BIT}; vkCmdPipelineBarrier(b, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &m, 0, nullptr, 0, nullptr);
        turn(b, c.im.i, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL); vkCmdCopyImageToBuffer(b, c.im.i, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, relay_.b, 1, &r); turn(b, c.im.i, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        m.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; m.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT; vkCmdPipelineBarrier(b, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &m, 0, nullptr, 0, nullptr);
        passed_on_ = most ? std::min(most, s.height) : 0;
    }
    // This memory's about to be drawn on: other pictures there are finished with. (Whichever is the same one stays.)
    void claim(u32 at, u32 n, const Surface* s, const DepthSurface* z) {
        for (auto i = canvases_.begin(); i != canvases_.end();) { Canvas& c = i->second; if (!meet(at, n, c.s.data, surface_bytes(c.s)) || (s && same(*s, c.s) && c.much == much_)) { ++i; continue; }
            if (s && c.newer && s->data == c.s.data && plain_bytes(c.s, c.much) && plain_bytes(*s, much_)) { pass_on(c, *s); c.newer = false; mem_.unguard(c.s.data); idle_.push_back(std::move(c)); if (idle_.size() > 6) { drop(idle_.front()); idle_.pop_front(); } i = canvases_.erase(i); continue; }
            settle(c); drop(c); i = canvases_.erase(i); }
        for (auto i = deeps_.begin(); i != deeps_.end();) { Deep& d = i->second; if (!d.s.data || !meet(at, n, d.s.data, d.bytes()) || (z && same(*z, d.s) && d.w == scene_.width && d.h == scene_.height && d.samples == samples_)) { ++i; continue; } settle(d); drop(d); i = deeps_.erase(i); }
    }
    void forget(u32 at, u32 n) { // the memory itself is going
        for (auto i = canvases_.begin(); i != canvases_.end();) if (meet(at, n, i->second.s.data, surface_bytes(i->second.s)) && !(open_ && &i->second == canvas_)) { drop(i->second); i = canvases_.erase(i); } else ++i;
        for (auto i = deeps_.begin(); i != deeps_.end();) if (i->second.s.data && meet(at, n, i->second.s.data, i->second.bytes()) && !(open_ && &i->second == deep_)) { drop(i->second); i = deeps_.erase(i); } else ++i;
    }
    VkRenderPass fill_pass(VkFormat to) { // for a picture that's made all at once from another
        VkRenderPass& p = fill_passes_[to]; if (p) return p;
        VkAttachmentDescription at{0, to, VK_SAMPLE_COUNT_1_BIT, VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_STORE, VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_DONT_CARE, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkAttachmentReference r{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL}; VkSubpassDescription sp{}; sp.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS; sp.colorAttachmentCount = 1; sp.pColorAttachments = &r;
        VkSubpassDependency dep[2] = {{VK_SUBPASS_EXTERNAL, 0, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, 0}, {0, VK_SUBPASS_EXTERNAL, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_SHADER_READ_BIT, 0}};
        VkRenderPassCreateInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO}; rp.attachmentCount = 1; rp.pAttachments = &at; rp.subpassCount = 1; rp.pSubpasses = &sp; rp.dependencyCount = 2; rp.pDependencies = dep; check(vkCreateRenderPass(dev_, &rp, nullptr, &p), "make a render pass"); return p;
    }
    // Distances as a picture of numbers, laid out as the Vita has them: every sample is a dot of its own.
    Far& far(Deep& d, u32 w, u32 h, VkCommandBuffer c) {
        Far& f = d.fars[u64(w) << 32 | h];
        VkPipeline& p = far_[d.samples == 4 ? 2 : d.samples - 1];
        if (!p) { const int n = int(d.across()); VkSpecializationMapEntry e{0, 0, 4}; VkSpecializationInfo sp{1, &e, 4, &n}; p = d.samples == 1 ? fill_pipeline(COPY_FRAGMENT, sizeof COPY_FRAGMENT, 1, fill_pass(VK_FORMAT_R32_SFLOAT)) : fill_pipeline(DISTANCES_FRAGMENT, sizeof DISTANCES_FRAGMENT, 1, fill_pass(VK_FORMAT_R32_SFLOAT), &sp); }
        if (!f.im.i) { f.im = image(w, h, VK_FORMAT_R32_SFLOAT, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, VK_IMAGE_ASPECT_COLOR_BIT, 1); VkFramebufferCreateInfo fi{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO}; fi.renderPass = fill_pass(VK_FORMAT_R32_SFLOAT); fi.attachmentCount = 1; fi.pAttachments = &f.im.v; fi.width = w; fi.height = h; fi.layers = 1; check(vkCreateFramebuffer(dev_, &fi, nullptr, &f.fb), "make a framebuffer"); }
        if (f.made == d.changed) return f;
        f.made = d.changed; const u32 mw = std::min(w, d.w * d.across()), mh = std::min(h, d.h * d.down());
        turn(c, d.im.i, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL, 1, DEPTHS);
        VkRenderPassBeginInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO}; VkClearValue cv{}; cv.color.float32[0] = 1; rp.renderPass = fill_pass(VK_FORMAT_R32_SFLOAT); rp.framebuffer = f.fb; rp.renderArea.extent = {w, h}; rp.clearValueCount = 1; rp.pClearValues = &cv; vkCmdBeginRenderPass(c, &rp, VK_SUBPASS_CONTENTS_INLINE);
        VkViewport vp{0, 0, float(mw), float(mh), 0, 1}; vkCmdSetViewport(c, 0, 1, &vp); fill(c, p, d.only, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL, mw, mh); vkCmdEndRenderPass(c);
        turn(c, d.im.i, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, 1, DEPTHS); return f;
    }
    VkImageView view(std::map<u32, VkImageView>& all, VkImage i, VkFormat f, u32 key, const char* order) { // which of the picture's colours goes in each: 0 to 3, or z(ero) or o(ne)
        VkImageView& v = all[key]; if (v) return v;
        auto from = [&](char c) { return c == 'z' ? VK_COMPONENT_SWIZZLE_ZERO : c == 'o' ? VK_COMPONENT_SWIZZLE_ONE : VkComponentSwizzle(VK_COMPONENT_SWIZZLE_R + (c - '0')); };
        VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO}; vi.image = i; vi.viewType = VK_IMAGE_VIEW_TYPE_2D; vi.format = f; vi.components = {from(order[0]), from(order[1]), from(order[2]), from(order[3])}; vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}; check(vkCreateImageView(dev_, &vi, nullptr, &v), "make an image"); return v;
    }
    // If a texture is just what's been drawn, it can be used where it is.
    bool drawn(const Texture& t, Seen& out) {
        if (t.cube() || t.mips() > 1) return false;
        const u32 type = t.type(); const bool rows = type == Texture::Linear || type == Texture::LinearStrided, tiled = type == Texture::Tiled; if (!rows && !tiled) return false;
        for (auto i = canvases_.upper_bound(t.data()); i != canvases_.begin();) { // whichever it's in, if any
            Canvas& c = (--i)->second; const Surface& s = c.s; if (!c.newer || t.data() - s.data >= surface_bytes(s)) { if (s.data + (16u << 20) < t.data()) break; continue; }
            const u32 px = surface_pixel(s.format), tpx = bits_per_pixel(t.base()) / 8, st = s.type >> 26, off = t.data() - s.data, w = t.width(), h = t.height(); if (!tpx || bits_per_pixel(t.base()) % 8) return false;
            const u32 row = type == Texture::Linear ? ((w + 7) & ~7u) * tpx : type == Texture::LinearStrided ? t.stride() : 0;
            if (tiled ? st != 1 || off || tpx != px || w != s.width || h != s.height || (w + 31) / 32 != (s.stride + 31) / 32 : st != 0 || row != s.stride * px) return false;
            const u32 x = tiled ? 0 : off % row, y = tiled ? 0 : off / row; const bool now = open_ && &c == canvas_, all = !off && w == s.width && h == s.height; char o[4]; c.used = scene_n_;
            auto packed = [&] { return u32(u8(o[0])) | u32(u8(o[1])) << 8 | u32(u8(o[2])) << 16 | u32(u8(o[3])) << 24; };
            const VkImageLayout was = now ? VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            if (c.much == RAW) { // the two halves of each dot, side by side
                const bool with_sign = t.base() == S8888; if (tiled || (t.base() != U8888 && !with_sign) || x > 4 || x % 4 || y || w > s.width * 2 || h > s.height || !read_as_drawn(with_sign ? 0xE0800000 : 0, t.base(), t.swizzle(), o)) return false;
                const u32 kind = with_sign ? 1 : t.curved() ? 2 : 0; const VkFormat f = with_sign ? FORMAT[1] : t.curved() ? VK_FORMAT_R8G8B8A8_SRGB : FORMAT[0]; Cut& u = c.cuts[{x, w, h, 16 + kind}];
                if (!u.im.i) { u.im = image(w, h, f, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, VK_IMAGE_ASPECT_COLOR_BIT, 1); VkFramebufferCreateInfo fi{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO}; fi.renderPass = fill_pass(f); fi.attachmentCount = 1; fi.pAttachments = &u.im.v; fi.width = w; fi.height = h; fi.layers = 1; check(vkCreateFramebuffer(dev_, &fi, nullptr, &u.fb), "make a framebuffer"); }
                if (u.made != c.changed) {
                    u.made = c.changed; VkPipeline& p = split_[kind * 2 + x / 4]; if (!p) { const int n[2] = {int(kind), int(x / 4)}; VkSpecializationMapEntry e[2] = {{0, 0, 4}, {1, 4, 4}}; VkSpecializationInfo sp{2, e, 8, n}; p = fill_pipeline(SPLIT_FRAGMENT, sizeof SPLIT_FRAGMENT, 1, fill_pass(f), &sp); }
                    if (now) turn(cmd_[0], c.im.i, was, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
                    VkRenderPassBeginInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO}; VkClearValue cv{}; rp.renderPass = fill_pass(f); rp.framebuffer = u.fb; rp.renderArea.extent = {w, h}; rp.clearValueCount = 1; rp.pClearValues = &cv; vkCmdBeginRenderPass(cmd_[0], &rp, VK_SUBPASS_CONTENTS_INLINE);
                    VkViewport vp{0, 0, float(w), float(h), 0, 1}; vkCmdSetViewport(cmd_[0], 0, 1, &vp); fill(cmd_[0], p, c.im.v, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, w, h); vkCmdEndRenderPass(cmd_[0]);
                    if (now) turn(cmd_[0], c.im.i, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, was);
                }
                out = {view(u.views, u.im.i, f, packed(), o), false, false}; return true;
            }
            if (tpx != px || x % px || x / px + w > s.width || y + h > s.height || !read_as_drawn(s.format, t.base(), t.swizzle(), o) || (t.curved() && c.much)) return false;
            const bool blunt = c.much == 2 && !filters32_; if (all && !now && !t.curved()) { out = {view(c.views, c.im.i, FORMAT[c.much], packed(), o), blunt, false}; return true; }
            // Part of it, or one that's being drawn on at the same time, when what's seen is how it was before: a copy
            const VkFormat f = t.curved() ? VK_FORMAT_R8G8B8A8_SRGB : FORMAT[c.much]; Cut& u = c.cuts[{x, y, w | h << 16, u32(t.curved())}]; if (!u.im.i) u.im = image(w, h, f, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_IMAGE_ASPECT_COLOR_BIT, 1);
            if (u.made != c.changed) {
                u.made = c.changed; turn(cmd_[0], c.im.i, was, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL); turn(cmd_[0], u.im.i, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
                VkImageCopy r{}; r.srcSubresource = r.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}; r.srcOffset = {i32(x / px), i32(y), 0}; r.extent = {w, h, 1}; vkCmdCopyImage(cmd_[0], c.im.i, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, u.im.i, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &r);
                turn(cmd_[0], u.im.i, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL); turn(cmd_[0], c.im.i, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, was);
            }
            out = {view(u.views, u.im.i, f, packed(), o), blunt, false}; return true;
        }
        for (auto& [k, d] : deeps_) if (d.newer && d.s.data == t.data() && d.only) {
            const u32 f = d.s.format, b = t.base(), row = tiled ? (t.width() + 31) & ~31u : type == Texture::Linear ? (t.width() + 7) & ~7u : t.stride() / (b == U16 ? 2 : 4);
            if (tiled != d.s.tiled || row != (tiled ? (d.s.stride + 31) & ~31u : d.s.stride) || t.width() < d.w * d.across() || t.height() < d.h * d.down() || (b == U16 ? f != 0x02444000 : b == X8U24 ? f != 0x01266000 : b == F32 || b == F32M ? f == 0x02444000 || f == 0x01266000 : true)) return false;
            d.used = scene_n_; Far& x = far(d, t.width(), t.height(), cmd_[0]); const char* w = one_order(t.swizzle()); char o[4]; for (u32 i = 0; i < 4; i++) o[i] = w[i] == '0' ? 'z' : w[i] == '1' ? 'o' : '0';
            out = {view(x.views, x.im.i, VK_FORMAT_R32_SFLOAT, t.swizzle(), o), !filters1_, false}; return true;
        }
        return false;
    }
    // Things nobody has used for a while.
    void tidy() {
        if (textures_.size() > 512) for (auto it = textures_.begin(); it != textures_.end();) { if (it->second.used + 300 < scene_n_) { discard(it->second.im); it = textures_.erase(it); } else ++it; }
        if (scene_n_ % 256) return;
        for (auto i = canvases_.begin(); i != canvases_.end();) if (i->second.used + 1200 < scene_n_) { settle(i->second); drop(i->second); i = canvases_.erase(i); } else ++i;
        for (auto i = deeps_.begin(); i != deeps_.end();) if (i->second.used + 1200 < scene_n_) { settle(i->second); drop(i->second); i = deeps_.erase(i); } else ++i;
        for (auto i = roughs_.begin(); i != roughs_.end();) if (i->second.used + 1200 < scene_n_) { for (auto& [k, f] : frames_) batch().rubbish.push_back([this, x = f] { vkDestroyFramebuffer(dev_, x, nullptr); }); frames_.clear(); discard(i->second.smooth); discard(i->second.before); i = roughs_.erase(i); } else ++i; // (a frame doesn't say which of these it's made with)
    }

    // ---- Textures
    Seen texture(const Texture& t) {
        std::array<u32, 4> key{t.w[1], t.w[2] & ~3u, t.w[3] & ~(3u << 26), (t.w[0] & 0x98000000) | (t.type() == Texture::LinearStrided ? t.stride() : t.mips())};
        if (Seen s; drawn(t, s)) return s;
        Cached& c = textures_[key]; bool first = c.used != scene_n_; c.used = scene_n_;
        if (c.bad && !first) throw Error("a texture that can't be used");
        if (!first) return {c.im.v, c.blunt, c.cube};
        auto all = levels(t); bool cube = t.cube(); u32 faces = cube ? 6 : 1, size = face_bytes(all), whole = size * (faces - 1) + (all.empty() ? 0 : all.back().at + all.back().bytes);
        c.bad = !size || !mem_.valid(t.data(), whole);
        if (c.bad) throw Error(size ? "a texture that isn't in memory" : fmt("texture format %08x isn't handled yet", t.format()));
        look(t.data(), whole); // (if some of it's been drawn, but it isn't used just as it was)
        u64 sum = hash(mem_.base() + t.data(), whole);
        if (t.base() == 0x94 || t.base() == 0x95) sum ^= hash(mem_.host(t.palette(), t.base() == 0x95 ? 1024 : 64), t.base() == 0x95 ? 1024 : 64);
        if (c.made && c.hash == sum) return {c.im.v, c.blunt, c.cube};
        // Not every device can blend between dots of 32-bit floats. Distances are worth keeping exact even so; the rest aren't.
        u32 much = detail(t.base()); if (much == 2 && !filters32_ && t.base() != F3232) much = 1;
        c.blunt = (much == 2 && !filters32_) || (much == 3 && !filters1_);
        uploads_++; bool made = c.im.i != VkImage{}; if (!made) c.im = image(all[0].width, all[0].height, t.curved() && !much ? VK_FORMAT_R8G8B8A8_SRGB : FORMAT[much], VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_IMAGE_ASPECT_COLOR_BIT, faces, u32(all.size()), 1, much == 3 ? one_order(t.swizzle()) : nullptr);
        turn(cmd_[0], c.im.i, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, faces);
        for (u32 n = 0; n < all.size(); n++) {
            const Level& l = all[n]; VkDeviceSize off, one = VkDeviceSize(l.width) * l.height; Buffer& b = take(one * PIXEL[much] * faces, 16, off);
            for (u32 f = 0; f < faces; f++) if (!decode(mem_, t, f, l, n, much, b.p + off + one * PIXEL[much] * f)) { c.bad = true; break; }
            copy_in(b.b, off, c.im.i, l.width, l.height, faces, n);
        }
        turn(cmd_[0], c.im.i, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, faces);
        if (c.bad) throw Error(fmt("texture format %08x isn't handled yet", t.format()));
        c.hash = sum; c.cube = cube; c.made = true; return {c.im.v, c.blunt, c.cube};
    }
    VkSampler sampler(const Texture& t, bool blunt = false) {
        u64 key = u64(blunt) << 32 | t.u_mode() | t.v_mode() << 3 | (t.mag() & 1) << 6 | (t.min() & 1) << 7 | u32(t.min() == 1 || t.min() == 2) << 8 | u32(t.mips() > 1) << 9 | u32(t.mip_blend()) << 10 | (t.mips() > 1 ? t.w[0] >> 21 & 63 : 0) << 11 | (t.mips() > 1 ? u32(std::lround(-t.bias() * 256)) & 0x1FFF : 0) << 17; VkSampler& s = samplers_[key]; if (s) return s;
        static const VkSamplerAddressMode mode[8] = {VK_SAMPLER_ADDRESS_MODE_REPEAT, VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_REPEAT, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER};
        VkSamplerCreateInfo i{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO}; i.magFilter = t.mag() & 1 ? VK_FILTER_LINEAR : VK_FILTER_NEAREST; i.minFilter = t.min() == 1 || t.min() == 2 ? VK_FILTER_LINEAR : VK_FILTER_NEAREST; if (blunt) i.magFilter = i.minFilter = VK_FILTER_NEAREST;
        auto pick = [&](u32 m) { return m == 3 && mirror_once_ ? VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE : mode[m]; }; i.addressModeU = pick(t.u_mode()); i.addressModeV = pick(t.v_mode()); i.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE; i.maxLod = 0.25f;
        if (t.mips() > 1) { i.maxLod = VK_LOD_CLAMP_NONE; i.mipmapMode = t.mip_blend() && !blunt ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST; i.mipLodBias = std::clamp(t.bias(), -max_bias_, max_bias_); }
        i.borderColor = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
        check(vkCreateSampler(dev_, &i, nullptr, &s), "make a sampler"); return s;
    }

    // ---- Shaders and pipelines
    static VkFormat attribute_format(u8 format, u32 n) {
        if (format == 10 && n && n <= 4) { static const VkFormat raw[4] = {VK_FORMAT_R32_UINT, VK_FORMAT_R32G32_UINT, VK_FORMAT_R32G32B32_UINT, VK_FORMAT_R32G32B32A32_UINT}; return raw[n - 1]; }
        static const VkFormat f[10][4] = {
            {VK_FORMAT_R8_UINT, VK_FORMAT_R8G8_UINT, VK_FORMAT_R8G8B8A8_UINT, VK_FORMAT_R8G8B8A8_UINT}, {VK_FORMAT_R8_SINT, VK_FORMAT_R8G8_SINT, VK_FORMAT_R8G8B8A8_SINT, VK_FORMAT_R8G8B8A8_SINT},
            {VK_FORMAT_R16_UINT, VK_FORMAT_R16G16_UINT, VK_FORMAT_R16G16B16A16_UINT, VK_FORMAT_R16G16B16A16_UINT}, {VK_FORMAT_R16_SINT, VK_FORMAT_R16G16_SINT, VK_FORMAT_R16G16B16A16_SINT, VK_FORMAT_R16G16B16A16_SINT},
            {VK_FORMAT_R8_UNORM, VK_FORMAT_R8G8_UNORM, VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_UNORM}, {VK_FORMAT_R8_SNORM, VK_FORMAT_R8G8_SNORM, VK_FORMAT_R8G8B8A8_SNORM, VK_FORMAT_R8G8B8A8_SNORM},
            {VK_FORMAT_R16_UNORM, VK_FORMAT_R16G16_UNORM, VK_FORMAT_R16G16B16A16_UNORM, VK_FORMAT_R16G16B16A16_UNORM}, {VK_FORMAT_R16_SNORM, VK_FORMAT_R16G16_SNORM, VK_FORMAT_R16G16B16A16_SNORM, VK_FORMAT_R16G16B16A16_SNORM},
            {VK_FORMAT_R16_SFLOAT, VK_FORMAT_R16G16_SFLOAT, VK_FORMAT_R16G16B16A16_SFLOAT, VK_FORMAT_R16G16B16A16_SFLOAT}, {VK_FORMAT_R32_SFLOAT, VK_FORMAT_R32G32_SFLOAT, VK_FORMAT_R32G32B32_SFLOAT, VK_FORMAT_R32G32B32A32_SFLOAT}};
        if (format > 9 || !n || n > 4) throw Error(fmt("vertex data of type %u isn't handled yet", format));
        return f[format][n - 1];
    }
    // Making one can take long enough to be seen as a stutter. So there are a few threads to help: they make what's just been asked for while the
    // scenes before it are still being drawn, and, when a program starts, everything that it needed the last times, from a list that's kept.
    using Key = std::array<u64, 5>;
    enum Stage { Waiting, Making, Made, Bad };
    struct Recipe { std::vector<VertexProgram::Attribute> attributes; std::vector<VertexProgram::Stream> streams; std::shared_ptr<gxp::Program> vertex, fragment; };
    struct Work { Key key{}; Recipe r; Stage stage = Waiting; VkPipeline p{}; std::string why; bool stored = false; };
    struct Module { Stage stage = Making; VkShaderModule m{}; std::string why; };
    std::pair<u32, u32> detail_of(const Scene& s) const {
        u32 n = s.samples > 2 ? 4 : s.samples; if (n == 2 && !(samples_ok_ & 2)) n = 4;
        if (n < 2 || !(samples_ok_ & n)) n = 1;
        u32 much = s.has_color ? surface_detail(s.color.format) : 0; if (much == 2 && n > 1) much = 1;
        if (much == 2 && s.color.format == 0x11000000) much = RAW;
        return {n, much};
    }
    Key key_of(const Draw& d, u32 samples, u32 much, bool fed, spirv::Finish finish) const { // everything about a pipeline that isn't in its two programs
        const State& s = *d.state; const FragmentProgram& f = *d.fp; const Stencil& a = s.stencil[0]; const Stencil& b = s.stencil[s.two_sided ? 1 : 0]; const bool lines = lines_ && s.polygon == 0x28000;
        return {d.vp->id, f.id, u64(d.primitive >> 26) | u64(s.cull) << 4 | u64(s.depth_func >> 22 & 7) << 8 | u64(s.depth_write) << 12 | u64(s.fragment_on) << 13 | u64(lines) << 14 | u64(s.bias_factor || s.bias_units) << 15 | u64(a.func >> 25 & 7) << 16 | u64(a.fail & 7) << 20 | u64(a.depth_fail & 7) << 24 | u64(a.pass & 7) << 28 | u64(b.func >> 25 & 7) << 32 | u64(b.fail & 7) << 36 | u64(b.depth_fail & 7) << 40 | u64(b.pass & 7) << 44,
            u64(f.blend) | u64(f.mask & 15) << 1 | u64(f.color_func & 15) << 8 | u64(f.alpha_func & 15) << 12 | u64(f.color_src & 15) << 16 | u64(f.color_dst & 15) << 20 | u64(f.alpha_src & 15) << 24 | u64(f.alpha_dst & 15) << 28, samples | u64(much) << 8 | u64(fed) << 16 | u64(finish) << 17 | u64(samples > 1 && scene_.each) << 20};
    }
    static spirv::Finish finish(const Scene& s, u32 much) { const u32 k = s.color.format & 0xF1800000; return !s.has_color ? spirv::Plain : much == RAW ? spirv::Raw : s.color.curved && !much ? spirv::Curved : k == 0x21000000 || k == 0x31000000 || k == 0x41000000 ? spirv::Positive : spirv::Plain; }
    // Scenes whose programs read the picture they're drawing on have to be started in another way, so it's noted which those are.
    static u64 place_of(const Scene& s) { return u64(s.color.data) << 32 ^ s.color.format ^ u64(s.width) << 12 ^ s.height; }
    bool read_while_drawn(const Scene& s) const { if (!s.has_color || (detail_of(s).first > 1 && !each_ok_) || detail_of(s).second == RAW) return false; std::lock_guard g(read_lock_); return read_.count(place_of(s)) != 0; }
    void wants_to_read(const Scene& s) { if (s.has_color) { std::lock_guard g(read_lock_); read_.insert(place_of(s)); } }
    mutable std::mutex read_lock_; std::set<u64> read_; bool fed_ = false, ordered_ = false; // ordered: the device sees to it that each dot's drawn in turn
    static Recipe recipe_of(const Draw& d) { return {d.vp->attributes, d.vp->streams, d.vp->code, d.fp->code}; }
    VkShaderModule module(u64 id, const std::function<std::vector<u32>()>& make) {
        std::unique_lock g(work_lock_); auto [it, first] = modules_.try_emplace(id); Module& m = it->second;
        if (first) {
            g.unlock(); VkShaderModule got{}; std::string why;
            try { auto code = make(); VkShaderModuleCreateInfo i{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO}; i.codeSize = code.size() * 4; i.pCode = code.data(); check(vkCreateShaderModule(dev_, &i, nullptr, &got), "take a shader"); }
            catch (const std::exception& e) { why = e.what(); got = {}; if (why.empty()) why = "a shader didn't work"; }
            g.lock(); m.m = got; m.why = why; m.stage = got ? Made : Bad; work_done_.notify_all();
        } else work_done_.wait(g, [&] { return m.stage != Making; });
        if (m.stage == Bad) throw Error(m.why);
        return m.m;
    }
    void work(Work& w, std::unique_lock<std::mutex>& g) { // makes one that's waiting
        w.stage = Making; g.unlock(); VkPipeline p{}; std::string why;
        try { p = make_pipeline(w.key, w.r); } catch (const std::exception& e) { why = e.what(); }
        g.lock(); w.p = p; w.why = why; w.stage = p ? Made : Bad; if (p) made_++; work_done_.notify_all();
    }
    VkPipeline pipeline(const Draw& d) {
        const Key key = key_of(d, samples_, much_, fed_, finish(scene_, much_)); auto it = pipelines_.find(key); if (it != pipelines_.end()) return it->second;
        last_made_ = scene_n_; struct T { std::atomic<u64>& t; std::chrono::steady_clock::time_point f = std::chrono::steady_clock::now(); ~T() { t += u64(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - f).count()); } } timed{making_};
        std::unique_lock g(work_lock_); auto [at, first] = works_.try_emplace(key); Work& w = at->second; if (first) { w.key = key; w.r = recipe_of(d); }
        if (w.stage == Waiting) work(w, g);
        while (w.stage == Making) { // somebody else is at it: help with the rest meanwhile
            Work* x = nullptr; while (!now_queue_.empty() && !x) { x = now_queue_.front(); now_queue_.pop_front(); if (x->stage != Waiting) x = nullptr; }
            if (x) work(*x, g); else work_done_.wait(g);
        }
        if (w.stage == Bad) throw Error(w.why);
        return pipelines_[key] = w.p;
    }
    void soon(const Scene& s, const Draw& d) override { // (called by the program's thread, ahead of the drawing)
        if (d.fp->code->reads_colour) wants_to_read(s);
        auto [samples, much] = detail_of(s); const Key key = key_of(d, samples, much, read_while_drawn(s), finish(s, much)); if (!expected_.insert(key).second) return;
        { std::lock_guard g(work_lock_); auto [at, first] = works_.try_emplace(key); if (!first) return; at->second.key = key; at->second.r = recipe_of(d); now_queue_.push_back(&at->second); }
        work_more_.notify_one();
    }
    void hand(u32 which) {
        if (!which) load();
        std::unique_lock g(work_lock_);
        for (;;) {
            work_more_.wait(g, [&] { return quit_ || !now_queue_.empty() || !later_queue_.empty() || (store_soon_ && !which); });
            if (quit_) return;
            if (!now_queue_.empty() || !later_queue_.empty()) { auto& q = now_queue_.empty() ? later_queue_ : now_queue_; Work* w = q.front(); q.pop_front(); if (w->stage == Waiting) work(*w, g); }
            else { store_soon_ = false; g.unlock(); store(); if (kept_ != made_) keep(); g.lock(); }
        }
    }
    // The list: programs as they were given to us, and what was drawn with them. Each entry has its size, its kind, and a sum to check it by.
    std::string list_file() const { return keep_file_ + ".list"; }
    static constexpr char LIST[9] = "VKLIST01";
    void load() {
        Bytes b; if (keep_file_.empty()) return;
        if (FILE* f = fopen(list_file().c_str(), "rb")) { fseek(f, 0, SEEK_END); long n = ftell(f); if (n >= 8 && n < 256 << 20) { b.resize(size_t(n)); rewind(f); if (fread(b.data(), 1, b.size(), f) != b.size()) b.clear(); } fclose(f); }
        if (b.size() < 8 || std::memcmp(b.data(), LIST, 8)) return;
        std::map<u64, std::shared_ptr<gxp::Program>> programs; std::vector<std::pair<Key, Recipe>> all; size_t at = 8;
        for (u32 h[4]; at + 16 <= b.size(); at += 16 + h[0]) {
            std::memcpy(h, &b[at], 16); u64 sum; std::memcpy(&sum, h + 2, 8); if (h[0] > b.size() - at - 16) break;
            const u8* p = &b[at + 16]; if (hash(p, h[0]) != sum) break;
            try {
                if (h[1] == 1) { programs[sum] = std::make_shared<gxp::Program>(gxp::parse(p, h[0])); }
                else if (h[1] == 2 && h[0] >= 64) {
                    Key k; u64 v, f; u32 n[2]; std::memcpy(&k, p, 40); std::memcpy(&v, p + 40, 8); std::memcpy(&f, p + 48, 8); std::memcpy(n, p + 56, 8); if (n[0] > 16 || n[1] > 16 || h[0] != 64 + n[0] * 8 + n[1] * 4) continue;
                    auto x = programs.find(v), y = programs.find(f); if (x == programs.end() || y == programs.end() || (k[4] >> 8 & 255) > RAW || (k[4] >> 8 & 255) == 3 || k[4] >> 19 || !detail_ok(u32(k[4] & 255))) continue;
                    Recipe r; r.attributes.resize(n[0]); r.streams.resize(n[1]); if (n[0]) std::memcpy(r.attributes.data(), p + 64, n[0] * 8); if (n[1]) std::memcpy(r.streams.data(), p + 64 + n[0] * 8, n[1] * 4); r.vertex = x->second; r.fragment = y->second; all.emplace_back(k, std::move(r));
                }
            } catch (const std::exception&) {}
        }
        std::lock_guard g(work_lock_); list_size_ = at; for (auto& [k, p] : programs) listed_.insert(k);
        for (auto& [k, r] : all) { auto [it, first] = works_.try_emplace(k); it->second.stored = true; if (first) { it->second.key = k; it->second.r = std::move(r); later_queue_.push_back(&it->second); } }
        if (!later_queue_.empty()) logf(Log::Info, "graphics: getting %zu things ready that were wanted before", later_queue_.size());
        work_more_.notify_all();
    }
    bool detail_ok(u32 samples) const { return samples == 1 || ((samples == 2 || samples == 4) && samples_ok_ & samples); }
    void store() { // adds what's new
        if (keep_file_.empty()) return;
        Bytes out; std::vector<Work*> done;
        {
            std::lock_guard g(work_lock_); if (!list_size_) out.insert(out.end(), LIST, LIST + 8);
            auto put = [&](u32 kind, const Bytes& b) { u32 h[2] = {u32(b.size()), kind}; u64 sum = hash(b.data(), b.size()); auto add = [&](const void* p, size_t n) { auto c = static_cast<const u8*>(p); out.insert(out.end(), c, c + n); }; add(h, 8); add(&sum, 8); add(b.data(), b.size()); return sum; };
            for (auto& [k, w] : works_) if (w.stage == Made && !w.stored && !w.r.fragment->raw.empty()) { // (one of our own isn't worth keeping)
                Bytes b(64); std::memcpy(b.data(), &k, 40); u32 n[2] = {u32(w.r.attributes.size()), u32(w.r.streams.size())}; std::memcpy(&b[56], n, 8); u32 i = 0;
                for (auto& p : {w.r.vertex, w.r.fragment}) { u64 sum = hash(p->raw.data(), p->raw.size()); if (listed_.insert(sum).second) put(1, p->raw); std::memcpy(&b[40 + i++ * 8], &sum, 8); }
                auto add = [&](const void* p, size_t size) { auto c = static_cast<const u8*>(p); b.insert(b.end(), c, c + size); }; add(w.r.attributes.data(), n[0] * 8); add(w.r.streams.data(), n[1] * 4);
                put(2, b); done.push_back(&w); w.stored = true;
            }
        }
        if (done.empty()) return;
        FILE* f = fopen(list_file().c_str(), list_size_ ? "r+b" : "wb"); if (!f) return;
        if (!fseek(f, long(list_size_), SEEK_SET) && fwrite(out.data(), 1, out.size(), f) == out.size()) list_size_ += out.size(); // (anything half-written at the end goes)
        fclose(f);
    }
    // One from its key and its programs. Any thread may do it.
    VkPipeline make_pipeline(const Key& key, const Recipe& r) {
        const u64 s = key[2], f = key[3]; const u32 samples = u32(key[4] & 255), much = u32(key[4] >> 8 & 255); const bool fed = key[4] >> 16 & 1; const auto finish = spirv::Finish(key[4] >> 17 & 3); auto bits = [](u64 v, u32 at, u32 n) { return u32(v >> at & ((1u << n) - 1)); };
        std::vector<spirv::Attribute> at; std::vector<VkVertexInputAttributeDescription> va; std::vector<VkVertexInputBindingDescription> vb; std::set<u32> streams;
        for (auto& x : r.attributes) {
            bool is_half = false; u32 bytes = 0; for (auto& p : r.vertex->parameters) if (p.category == gxp::Parameter::Attribute && p.resource == x.reg) { is_half = p.type == 1; if ((p.type == 7 || p.type == 8) && x.format != 10) bytes = x.format == 4 ? 255 : x.format == 5 ? 127 : 1; }
            if (x.stream >= r.streams.size()) throw Error("vertex data from nowhere");
            va.push_back({u32(at.size()), x.stream, attribute_format(x.format, x.components), x.offset}); at.push_back({x.reg, x.components, is_half, x.format < 4, (x.format & 1) != 0, x.format == 10, bytes}); streams.insert(x.stream);
        }
        for (u32 i : streams) vb.push_back({i, r.streams[i].stride, r.streams[i].source >= 2 ? VK_VERTEX_INPUT_RATE_INSTANCE : VK_VERTEX_INPUT_RATE_VERTEX});
        VkPipelineShaderStageCreateInfo st[2]{};
        st[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, module(key[0], [&] { return spirv::vertex(*r.vertex, at); }), "main", nullptr};
        st[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, module(key[1] ^ (r.fragment->reads_colour && fed ? samples > 1 ? 0xFED2 : 0xFED : 0) ^ u64(finish) * 0xC0BE00000ull, [&] { return spirv::fragment(*r.fragment, !fed ? 0 : samples > 1 ? 2 : 1, finish); }), "main", nullptr};
        VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO}; vi.vertexAttributeDescriptionCount = u32(va.size()); vi.pVertexAttributeDescriptions = va.data(); vi.vertexBindingDescriptionCount = u32(vb.size()); vi.pVertexBindingDescriptions = vb.data();
        static const VkPrimitiveTopology topo[] = {VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_PRIMITIVE_TOPOLOGY_LINE_LIST, VK_PRIMITIVE_TOPOLOGY_POINT_LIST, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN};
        if (bits(s, 0, 4) > 4) throw Error("triangles with marked edges aren't handled yet");
        VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO}; ia.topology = topo[bits(s, 0, 4)];
        VkPipelineViewportStateCreateInfo vs{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO}; vs.viewportCount = vs.scissorCount = 1;
        VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO}; rs.polygonMode = bits(s, 14, 1) ? VK_POLYGON_MODE_LINE : VK_POLYGON_MODE_FILL; rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE; rs.lineWidth = 1; rs.depthBiasEnable = bits(s, 15, 1);
        rs.cullMode = bits(s, 4, 2) == 1 ? VK_CULL_MODE_BACK_BIT : bits(s, 4, 2) == 2 ? VK_CULL_MODE_FRONT_BIT : VK_CULL_MODE_NONE;
        VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO}; ms.rasterizationSamples = VkSampleCountFlagBits(samples); ms.sampleShadingEnable = each_ok_ && key[4] >> 20 & 1; ms.minSampleShading = 1;
        // Comparisons come in the same order as Vulkan's; stencil operations nearly do.
        static const VkStencilOp ops[8] = {VK_STENCIL_OP_KEEP, VK_STENCIL_OP_ZERO, VK_STENCIL_OP_REPLACE, VK_STENCIL_OP_INCREMENT_AND_CLAMP, VK_STENCIL_OP_DECREMENT_AND_CLAMP, VK_STENCIL_OP_INVERT, VK_STENCIL_OP_INCREMENT_AND_WRAP, VK_STENCIL_OP_DECREMENT_AND_WRAP};
        auto face = [&](u32 at) { return VkStencilOpState{ops[bits(s, at + 4, 3)], ops[bits(s, at + 12, 3)], ops[bits(s, at + 8, 3)], VkCompareOp(bits(s, at, 3)), 0, 0, 0}; };
        VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO}; ds.depthTestEnable = VK_TRUE; ds.depthWriteEnable = bits(s, 12, 1); ds.depthCompareOp = VkCompareOp(bits(s, 8, 3)); ds.stencilTestEnable = VK_TRUE; ds.front = face(32); ds.back = face(16); // (what's clockwise is the front to SceGxm: when it's told to leave out the others, it's the front's settings that count, as Unity has it)
        static const VkBlendFactor bf[12] = {VK_BLEND_FACTOR_ZERO, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_SRC_COLOR, VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR, VK_BLEND_FACTOR_SRC_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, VK_BLEND_FACTOR_DST_COLOR, VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR, VK_BLEND_FACTOR_DST_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA, VK_BLEND_FACTOR_SRC_ALPHA_SATURATE, VK_BLEND_FACTOR_ONE};
        static const VkBlendOp bo[6] = {VK_BLEND_OP_ADD, VK_BLEND_OP_ADD, VK_BLEND_OP_SUBTRACT, VK_BLEND_OP_REVERSE_SUBTRACT, VK_BLEND_OP_MIN, VK_BLEND_OP_MAX};
        VkPipelineColorBlendAttachmentState ba{}; const u32 color_func = bits(f, 8, 4), alpha_func = bits(f, 12, 4), mask = bits(f, 1, 4); ba.blendEnable = bits(f, 0, 1) && (color_func || alpha_func) && (much < 2 || (much == 2 && blends32_));
        auto fac = [&](u32 x, bool on, bool src) { return on ? bf[std::min(x, 11u)] : src ? VK_BLEND_FACTOR_ONE : VK_BLEND_FACTOR_ZERO; };
        ba.srcColorBlendFactor = fac(bits(f, 16, 4), color_func, true); ba.dstColorBlendFactor = fac(bits(f, 20, 4), color_func, false); ba.colorBlendOp = bo[std::min(color_func, 5u)];
        ba.srcAlphaBlendFactor = fac(bits(f, 24, 4), alpha_func, true); ba.dstAlphaBlendFactor = fac(bits(f, 28, 4), alpha_func, false); ba.alphaBlendOp = bo[std::min(alpha_func, 5u)];
        ba.colorWriteMask = bits(s, 13, 1) ? VkColorComponentFlags(mask >> 1 | (mask & 1) << 3) : 0; // SceGxm's order is A, R, G, B
        VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO}; cb.attachmentCount = 1; cb.pAttachments = &ba; if (fed && ordered_) cb.flags = 1; // RASTERIZATION_ORDER_ATTACHMENT_ACCESS
        static const VkDynamicState dy[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_DEPTH_BIAS, VK_DYNAMIC_STATE_STENCIL_REFERENCE, VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK, VK_DYNAMIC_STATE_STENCIL_WRITE_MASK};
        VkPipelineDynamicStateCreateInfo dc{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO}; dc.dynamicStateCount = 6; dc.pDynamicStates = dy;
        VkGraphicsPipelineCreateInfo gi{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO}; gi.stageCount = 2; gi.pStages = st; gi.pVertexInputState = &vi; gi.pInputAssemblyState = &ia; gi.pViewportState = &vs; gi.pRasterizationState = &rs; gi.pMultisampleState = &ms; gi.pDepthStencilState = &ds; gi.pColorBlendState = &cb; gi.pDynamicState = &dc; gi.layout = layout_; gi.renderPass = pass_[much][(samples > 1 ? samples == 2 ? 4 : 5 : 0) + (fed ? FED : 0)];
        VkPipeline p{}; check(vkCreateGraphicsPipelines(dev_, cache_, 1, &gi, nullptr, &p), "make a pipeline"); return p;
    }

    // ---- One draw
    VkDescriptorSet new_set() {
        auto& pools_ = batch().pools; auto& pool_i_ = batch().pool_i; for (;; pool_i_++) {
            if (pool_i_ == pools_.size()) {
                VkDescriptorPoolSize ps[4] = {{VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT, 512}, {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1024}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC, 1024}, {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1024 * spirv::TEXTURES}};
                VkDescriptorPoolCreateInfo i{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO}; i.maxSets = 512; i.poolSizeCount = 4; i.pPoolSizes = ps; VkDescriptorPool p; check(vkCreateDescriptorPool(dev_, &i, nullptr, &p), "make a pool"); pools_.push_back(p);
            }
            VkDescriptorSetAllocateInfo a{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO}; a.descriptorPool = pools_[pool_i_]; a.descriptorSetCount = 1; a.pSetLayouts = &set_layout_;
            VkDescriptorSet s; if (vkAllocateDescriptorSets(dev_, &a, &s) == VK_SUCCESS) return s;
        }
    }
    std::pair<VkBuffer, u32> uniforms(u32 addr, u32 regs, const u8* copied) {
        VkDeviceSize n = std::max(16u, (regs * 4 + 15) & ~15u), off; if (n > ubo_max_) throw Error("a program with more uniforms than this device allows");
        Buffer& b = take(n, ubo_align_, off); std::memset(b.p + off, 0, n);
        if (copied) std::memcpy(b.p + off, copied, regs * 4); else if (addr && regs) std::memcpy(b.p + off, mem_.host(addr, regs * 4), regs * 4);
        return {b.b, u32(off)};
    }
    // The buffers that a program reads for itself, one after another as gxp::Program::blocks says.
    std::pair<VkBuffer, u32> blocks(const gxp::Program& p, const u32* from, u32 defaults) {
        if (p.blocks_size > 128 << 20) throw Error("a program with too many uniform buffers");
        VkDeviceSize off; Buffer& b = take(p.blocks_size, ubo_align_, off); std::memset(b.p + off, 0, 16);
        for (auto& k : p.blocks) {
            u32 a = k.index == gxp::Program::DEFAULT_UNIFORMS ? defaults : from && k.index < 14 ? from[k.index] : 0; u8* to = b.p + off + k.at;
            u32 n = k.size; if (a && k.sure) while (n > k.sure && !mem_.valid(a, n)) n = std::max(k.sure, n - 1024);
            if (!a) std::memset(to, 0, k.size); else { std::memcpy(to, mem_.host(a, n), n); if (n < k.size) std::memset(to + n, 0, k.size - n); }
        }
        return {b.b, u32(off)};
    }
    void put(const Draw& d) {
        VkPipeline p = pipeline(d); const State& s = *d.state; VkCommandBuffer c = cmd_[1];
        // Indices, and the range of vertices they use
        u32 isize = d.index_format ? 4 : 2, lo = ~0u, hi = 0; const u8* idx = mem_.host(d.indices, d.count * isize);
        auto range = [&]<class T>(T) { T a = T(~T(0)), b = 0; for (u32 i = 0; i < d.count; i++) { T v; std::memcpy(&v, idx + size_t(i) * sizeof v, sizeof v); a = std::min(a, v); b = std::max(b, v); } lo = a; hi = b; }; // (simple enough to be done many at a time)
        if (isize == 2) range(u16{}); else range(u32{}); if (d.vp->code->flags & 0x20000) lo = 0; // (its number's wanted as it is)
        VkDeviceSize ioff; Buffer& ib = take(d.count * isize, 4, ioff); std::memcpy(ib.p + ioff, idx, d.count * isize); VkBuffer ibuf = ib.b;
        std::vector<std::pair<u32, std::pair<VkBuffer, VkDeviceSize>>> vbs;
        for (u32 i = 0; i < d.vp->streams.size() && i < 16; i++) {
            u32 reach = 0; for (auto& a : d.vp->attributes) if (a.stream == i) { static const u8 z[] = {1, 1, 2, 2, 1, 1, 2, 2, 2, 4}; reach = std::max<u32>(reach, a.offset + a.components * z[std::min<u8>(a.format, 9)]); }
            if (!reach) continue;
            bool inst = d.vp->streams[i].source >= 2; u32 stride = d.vp->streams[i].stride, first = inst ? 0 : lo, n = inst ? d.instances : hi - lo + 1; u64 bytes = u64(stride) * (n - 1) + reach;
            if (bytes > 64 << 20) throw Error("far too many vertices");
            VkDeviceSize off; Buffer& b = take(bytes + 8, 16, off); // (some formats read a little past the end)
            std::memcpy(b.p + off, mem_.host(d.streams[i] + first * stride, u32(bytes)), bytes); vbs.push_back({i, {b.b, off}});
        }
        auto vu = uniforms(d.vertex_uniforms, d.vp->code->default_uniforms, d.vertex_data), fu = uniforms(d.fragment_uniforms, d.fp->code->default_uniforms, d.fragment_data);
        auto vm = blocks(*d.vp->code, d.vertex_blocks, d.vertex_uniforms), fm = blocks(*d.fp->code, d.fragment_blocks, d.fragment_uniforms);
        // Textures: those the program names
        std::vector<u64> key{u64(vu.first), u64(fu.first), u64(vm.first), u64(fm.first), d.vp->code->default_uniforms, d.fp->code->default_uniforms, d.vp->code->blocks_size, d.fp->code->blocks_size}; std::vector<VkDescriptorImageInfo> ii; std::vector<u32> units; ii.reserve(32);
        auto need = [&](u32 unit, bool cube, const Texture* from, u32 binding) {
            if (unit >= 16 || !from || std::find(units.begin(), units.end(), binding + unit) != units.end()) return;
            if (from == d.vertex_textures && !for_vertices_) { for_vertices_ = true; VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT}; vkCmdPipelineBarrier(cmd_[0], VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_VERTEX_SHADER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr); }
            Seen t = texture(from[unit]); if (t.cube != cube) throw Error(fmt("a %s texture where a %s one should be", t.cube ? "cube" : "flat", cube ? "cube" : "flat"));
            units.push_back(binding + unit); ii.push_back({sampler(from[unit], t.blunt), t.v, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}); key.push_back(binding + unit); key.push_back(u64(ii.back().imageView)); key.push_back(u64(ii.back().sampler)); };
        for (auto& i : d.fp->code->inputs) if (i.coord >= 0) need(i.unit, i.cube, d.textures, 2);
        for (auto& i : d.fp->code->reads) need(i.unit, i.cube, d.textures, 2);
        for (auto& i : d.vp->code->reads) need(i.unit, i.cube, d.vertex_textures, spirv::VERTEX_TEXTURES);
        if (key != set_key_) {
            set_ = new_set(); set_key_ = key; std::vector<VkWriteDescriptorSet> w; VkDescriptorBufferInfo bi[4] = {{vu.first, 0, std::max(16u, (d.vp->code->default_uniforms * 4 + 15) & ~15u)}, {fu.first, 0, std::max(16u, (d.fp->code->default_uniforms * 4 + 15) & ~15u)}, {vm.first, 0, d.vp->code->blocks_size}, {fm.first, 0, d.fp->code->blocks_size}};
            for (u32 i = 0; i < 4; i++) { VkWriteDescriptorSet x{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}; x.dstSet = set_; x.dstBinding = i < 2 ? i : spirv::VERTEX_MEMORY + i - 2; x.descriptorCount = 1; x.descriptorType = i < 2 ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC; x.pBufferInfo = &bi[i]; w.push_back(x); }
            for (u32 i = 0; i < units.size(); i++) { VkWriteDescriptorSet x{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}; x.dstSet = set_; x.dstBinding = units[i]; x.descriptorCount = 1; x.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; x.pImageInfo = &ii[i]; w.push_back(x); }
            VkDescriptorImageInfo pic{}; if (fed_) { pic = {{}, samples_ > 1 ? rough(scene_.width, scene_.height).smooth.v : canvas_->im.v, VK_IMAGE_LAYOUT_GENERAL}; VkWriteDescriptorSet x{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}; x.dstSet = set_; x.dstBinding = spirv::PICTURE; x.descriptorCount = 1; x.descriptorType = VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT; x.pImageInfo = &pic; w.push_back(x); }
            vkUpdateDescriptorSets(dev_, u32(w.size()), w.data(), 0, nullptr);
        }
        if (fed_ && !ordered_ && d.fp->code->reads_colour) { VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_INPUT_ATTACHMENT_READ_BIT}; vkCmdPipelineBarrier(c, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_DEPENDENCY_BY_REGION_BIT, 1, &mb, 0, nullptr, 0, nullptr); }
        if (p != bound_pipeline_) { vkCmdBindPipeline(c, VK_PIPELINE_BIND_POINT_GRAPHICS, p); bound_pipeline_ = p; }
        u32 dyn[4] = {vu.second, fu.second, vm.second, fm.second}; vkCmdBindDescriptorSets(c, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 1, &set_, 4, dyn);
        for (auto& [i, b] : vbs) vkCmdBindVertexBuffers(c, i, 1, &b.first, &b.second);
        vkCmdBindIndexBuffer(c, ibuf, ioff, d.index_format ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16);
        // Vulkan's clip space, from the Vita's: window = offset + scale * position / w
        float W = float(scene_.width), H = float(scene_.height), pc[8] = {2 / W, 2 / H, 1, 1, -1, -1, 0, 0};
        if (s.viewport_on) { const float* v = s.viewport; const float q[8] = {2 * v[1] / W, 2 * v[3] / H, v[5], 1, 2 * v[0] / W - 1, 2 * v[2] / H - 1, v[4], 0}; std::memcpy(pc, q, 32); }
        vkCmdPushConstants(c, layout_, VK_SHADER_STAGE_VERTEX_BIT, 0, 32, pc);
        VkRect2D sc{{0, 0}, {scene_.width, scene_.height}};
        if (s.clip_mode == 0x40000000) sc.extent = {0, 0};
        else if (s.clip_mode == 0x80000000) { u32 x1 = std::min(s.clip[2] + 1, scene_.width), y1 = std::min(s.clip[3] + 1, scene_.height), x0 = std::min(s.clip[0], x1), y0 = std::min(s.clip[1], y1); sc = {{i32(x0), i32(y0)}, {x1 - x0, y1 - y0}}; }
        vkCmdSetScissor(c, 0, 1, &sc); vkCmdSetDepthBias(c, float(s.bias_units), 0, float(s.bias_factor));
        for (int f = 0; f < 2; f++) { const Stencil& x = s.stencil[f && s.two_sided]; auto w = f ? VK_STENCIL_FACE_FRONT_BIT : VK_STENCIL_FACE_BACK_BIT; vkCmdSetStencilReference(c, w, x.ref); vkCmdSetStencilCompareMask(c, w, x.compare); vkCmdSetStencilWriteMask(c, w, x.write); }
        vkCmdDrawIndexed(c, d.count, d.instances, 0, -i32(lo), 0);
    }

    Memory& mem_; std::function<void(const std::string&)> problem_; std::set<std::string> told_; std::string name_; void* lib_ = nullptr;
    VkInstance inst_{}; VkPhysicalDevice phy_{}; VkDevice dev_{}; VkQueue queue_{}; VkCommandPool pool_{}; VkCommandBuffer cmd_[2]{}; static constexpr u32 FED = 12; VkRenderPass pass_[5][24]{}; VkDescriptorSetLayout set_layout_{}; VkPipelineLayout layout_{};
    VkPhysicalDeviceMemoryProperties memory_{}; VkFormat depth_format_{}; VkDeviceSize ubo_align_ = 256; u32 ubo_max_ = 16384; float max_bias_ = 2; u32 samples_ok_ = 1; bool each_ok_ = false; bool mirror_once_ = false, more_features_ = false; VkPipeline copy_[3][4]{}; u32 much_ = 0; bool filters32_ = false, filters1_ = false, blends32_ = false; VkSampler plain_{}; bool lines_ = false; VkPipeline far_[3]{}; VkRenderPass unused_{}; u32 far_ok_ = 0;
    u32 followers_ = 0; std::deque<Canvas> idle_; Buffer relay_; u32 passed_on_ = 0; std::map<VkFormat, VkRenderPass> fill_passes_; VkPipeline split_[6]{};
    std::map<u32, Canvas> canvases_; std::map<std::array<u32, 4>, Deep> deeps_; std::map<std::array<u32, 4>, Rough> roughs_; std::map<std::array<u64, 3>, VkFramebuffer> frames_; std::map<std::array<u32, 4>, Cached> textures_; std::map<u64, VkSampler> samplers_; struct KeyHash { size_t operator()(const std::array<u64, 5>& k) const { u64 h = 0; for (u64 x : k) h = (h ^ x) * 0x9E3779B97F4A7C15ull, h ^= h >> 29; return size_t(h); } };
    std::unordered_map<Key, VkPipeline, KeyHash> pipelines_; std::unordered_set<Key, KeyHash> expected_; // the drawing thread's, and the program's thread's
    std::mutex work_lock_; std::condition_variable work_more_, work_done_; std::map<Key, Work> works_; std::map<u64, Module> modules_; std::deque<Work*> now_queue_, later_queue_; std::vector<std::thread> hands_; std::set<u64> listed_; size_t list_size_ = 0; bool quit_ = false, store_soon_ = false; std::atomic<u64> made_{0}, kept_{0}; u64 last_stored_ = 0;
    Batch batches_[BATCHES]; u32 now_ = 0; std::vector<VkCommandBuffer> ready_; static constexpr u32 PICTURES = BATCHES + 1; Shown pictures_[PICTURES], *best_ = nullptr; std::vector<u32> last_; u32 last_w_ = 0, last_h_ = 0; u64 last_n_ = 0; u32 picture_ = 0; u64 picture_n_ = 0, given_ = 0, then_[6]{}; std::atomic<u64> settled_{0}, draws_{0}, uploads_{0}, waited_{0}, making_{0}, scenes_{0}; std::mutex picture_lock_; std::atomic<bool> showing_{false}; VkPipelineCache cache_{}; std::string keep_file_; u64 last_made_ = 0; Buffer back_; bool flush_soon_ = false, for_vertices_ = false, keep_ = false;
    Scene scene_; Canvas* canvas_ = nullptr; Deep* deep_ = nullptr; u64 scene_n_ = 0; u32 samples_ = 1; bool open_ = false; VkPipeline bound_pipeline_{}; VkDescriptorSet set_{}; std::vector<u64> set_key_;
};
std::unique_ptr<Renderer> make_renderer(Memory& m, std::function<void(const std::string&)> p, const std::string& keep, bool apart) { std::unique_ptr<Renderer> r = std::make_unique<Vulkan>(m, std::move(p), keep); return apart ? put_apart(m, std::move(r)) : std::move(r); }
}
