// SPDX-License-Identifier: GPL-3.0-or-later
#include "renderer.h"
#include "spirv.h"
#include "formats.h"
#include <algorithm>
#include <set>
#include <dlfcn.h>
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

namespace gxm {
#include "copy.inc"
// Vulkan is loaded when first wanted: the rest of the emulator runs without it.
#define GLOBAL_FUNCTIONS(X) X(CreateInstance)
#define INSTANCE_FUNCTIONS(X) X(DestroyInstance) X(EnumeratePhysicalDevices) X(EnumerateDeviceExtensionProperties) X(GetPhysicalDeviceProperties) X(GetPhysicalDeviceFeatures) X(GetPhysicalDeviceMemoryProperties) \
    X(GetPhysicalDeviceQueueFamilyProperties) X(GetPhysicalDeviceFormatProperties) X(CreateDevice) X(GetDeviceProcAddr)
#define DEVICE_FUNCTIONS(X) X(DestroyDevice) X(DeviceWaitIdle) X(GetDeviceQueue) X(CreateCommandPool) X(DestroyCommandPool) X(ResetCommandPool) X(AllocateCommandBuffers) X(BeginCommandBuffer) X(EndCommandBuffer) X(QueueSubmit) \
    X(CreateFence) X(DestroyFence) X(WaitForFences) X(ResetFences) X(CreateBuffer) X(DestroyBuffer) X(GetBufferMemoryRequirements) X(BindBufferMemory) X(CreateImage) X(DestroyImage) X(GetImageMemoryRequirements) X(BindImageMemory) \
    X(AllocateMemory) X(FreeMemory) X(MapMemory) X(InvalidateMappedMemoryRanges) X(CreateImageView) X(DestroyImageView) X(CreateSampler) X(DestroySampler) X(CreateRenderPass) X(DestroyRenderPass) X(CreateFramebuffer) X(DestroyFramebuffer) \
    X(CreateShaderModule) X(DestroyShaderModule) X(CreateDescriptorSetLayout) X(DestroyDescriptorSetLayout) X(CreatePipelineLayout) X(DestroyPipelineLayout) X(CreateGraphicsPipelines) X(DestroyPipeline) X(CreateDescriptorPool) \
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
    struct Target { Image color, depth, smooth, before, far; VkFramebuffer fb{}, far_fb{}; VkImageView depth_only{}; Buffer back, depth_back; u64 used = 0; bool kept = false; };
    struct Waiting { Target* t; DepthSurface s; u32 w, h, samples; u64 sign; }; // distances that are only in the graphics processor so far
    struct Cached { Image im; bool blunt = false; u64 hash = 0, checked = 0, used = 0; u32 w = 0, h = 0; bool cube = false, bad = false; bool made = false; };
    static constexpr VkFormat FORMAT[4] = {VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R16G16B16A16_SFLOAT, VK_FORMAT_R32G32B32A32_SFLOAT, VK_FORMAT_R32_SFLOAT}; static constexpr u32 PIXEL[4] = {4, 8, 16, 4}; // by how much detail they have. The last is for textures of one float
    static constexpr VkDeviceSize CHUNK = 8 << 20;
public:
    Vulkan(Memory& m, std::function<void(const std::string&)> problem) : mem_(m), problem_(std::move(problem)) { try { start(); } catch (...) { stop(); throw; } }
    ~Vulkan() override { stop(); }
    std::string device() const override { return name_; }

    void begin(const Scene& s) override {
        scene_ = s; scene_n_++; open_ = true;
        for (Buffer& c : chunks_) c.used = 0;
        chunk_ = 0; bound_pipeline_ = {}; set_key_.clear();
        vkResetCommandPool(dev_, pool_, 0);
        for (VkDescriptorPool p : pools_) vkResetDescriptorPool(dev_, p, 0);
        pool_i_ = 0;
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO}; bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        check(vkBeginCommandBuffer(cmd_[0], &bi), "begin"); check(vkBeginCommandBuffer(cmd_[1], &bi), "begin");
        tidy();
        samples_ = s.samples > 2 ? 4 : s.samples; if (samples_ == 2 && !(samples_ok_ & 2)) samples_ = 4;
        if (samples_ < 2 || !(samples_ok_ & samples_)) samples_ = 1;
        much_ = s.has_color ? surface_detail(s.color.format) : 0; if (much_ == 2 && samples_ > 1) much_ = 1;
        // With several samples to a pixel, distances that are kept for a later scene stay in the graphics processor. They're put in the Vita's memory if something looks at them there.
        const bool many = samples_ > 1; const u32 again = many && (s.kept.load || s.kept.store) ? s.kept.data : 0; target_ = &target(s.width, s.height, samples_, much_, again);
        const u32 keep = many ? (s.kept.load && target_->kept ? 1 : 0) | (s.kept.store ? 2 : 0) : (s.kept.load ? 1 : 0) | (s.kept.store ? 2 : 0);
        if (s.kept.store) waiting_.erase(s.kept.data);
        keeps_ = many && s.kept.store && far_ok_ & samples_ ? s.kept : DepthSurface{};
        if (many) { target_->kept = s.kept.store; scene_.kept.load = scene_.kept.store = false; }
        // Start from what's in the Vita's memory, as the hardware does.
        VkDeviceSize n = VkDeviceSize(s.width) * s.height * PIXEL[much_], off; Buffer& b = take(n, 16, off);
        if (s.has_color) load_surface(mem_, s.color, much_, b.p + off); else std::memset(b.p + off, 0, n);
        VkImage first = samples_ > 1 ? target_->before.i : target_->color.i;
        move(cmd_[0], first, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1);
        copy_in(b.b, off, first, s.width, s.height, 1);
        move(cmd_[0], first, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, samples_ > 1 ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, 1);
        if (scene_.kept.load) {
            Buffer& z = take(VkDeviceSize(s.width) * s.height * 4, 16, off); load_depth(mem_, s.kept, s.width, s.height, reinterpret_cast<float*>(z.p + off));
            if (depth_format_ == VK_FORMAT_D24_UNORM_S8_UINT) for (size_t i = 0; i < size_t(s.width) * s.height; i++) { float d; std::memcpy(&d, z.p + off + i * 4, 4); u32 v = u32(double(d) * 16777215. + .5); std::memcpy(z.p + off + i * 4, &v, 4); }
            depth_move(VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
            VkBufferImageCopy c{}; c.bufferOffset = off; c.imageSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1}; c.imageExtent = {s.width, s.height, 1}; vkCmdCopyBufferToImage(cmd_[0], z.b, target_->depth.i, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
            depth_move(VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
        }
        VkRenderPassBeginInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO}; VkClearValue cv[2]{}; cv[1].depthStencil = {std::clamp(s.depth, 0.f, 1.f), s.stencil};
        rp.renderPass = many ? pass_[much_][(samples_ == 2 ? 4 : 5) + keep * 2] : pass_[much_][keep]; rp.framebuffer = target_->fb; rp.renderArea.extent = {s.width, s.height}; rp.clearValueCount = 2; rp.pClearValues = cv;
        vkCmdBeginRenderPass(cmd_[1], &rp, VK_SUBPASS_CONTENTS_INLINE);
        VkViewport vp{0, 0, float(s.width), float(s.height), 0, 1}; vkCmdSetViewport(cmd_[1], 0, 1, &vp);
        if (samples_ > 1) draw_before();
    }
    void draw(const Draw& d) override {
        if (!open_ || !d.count) return;
        try { put(d); } catch (const std::exception& e) { if (told_.insert(e.what()).second) problem_(e.what()); }
    }
    void end() override {
        if (!open_) return;
        open_ = false;
        vkCmdEndRenderPass(cmd_[1]);
        VkBufferImageCopy c{}; c.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}; c.imageExtent = {scene_.width, scene_.height, 1};
        vkCmdCopyImageToBuffer(cmd_[1], target_->color.i, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, target_->back.b, 1, &c);
        if (scene_.kept.store) {
            if (!target_->depth_back.b) target_->depth_back = buffer(VkDeviceSize(scene_.width) * scene_.height * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_MEMORY_PROPERTY_HOST_CACHED_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
            c.imageSubresource.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT; vkCmdCopyImageToBuffer(cmd_[1], target_->depth.i, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, target_->depth_back.b, 1, &c);
        }
        VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT};
        vkCmdPipelineBarrier(cmd_[1], VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
        check(vkEndCommandBuffer(cmd_[0]), "finish"); check(vkEndCommandBuffer(cmd_[1]), "finish");
        send(2, cmd_);
        if (scene_.kept.store) {
            Buffer& z = target_->depth_back; fresh(z);
            if (depth_format_ == VK_FORMAT_D24_UNORM_S8_UINT) for (size_t i = 0; i < size_t(scene_.width) * scene_.height; i++) { u32 v; std::memcpy(&v, z.p + i * 4, 4); float d = float(v & 0xFFFFFF) / 16777215.f; std::memcpy(z.p + i * 4, &d, 4); }
            store_depth(mem_, scene_.kept, scene_.width, scene_.height, reinterpret_cast<const float*>(z.p));
        }
        if (keeps_.data) waiting_[keeps_.data] = {target_, keeps_, scene_.width, scene_.height, samples_, sign(keeps_, scene_.width, scene_.height, samples_)};
        if (!scene_.has_color) return;
        fresh(target_->back);
        store_surface(mem_, scene_.color, much_, target_->back.p);
    }
private:
    void fresh(Buffer& b) { if (!b.coherent) { VkMappedMemoryRange r{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, nullptr, b.m, 0, VK_WHOLE_SIZE}; vkInvalidateMappedMemoryRanges(dev_, 1, &r); } }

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
        VkPhysicalDeviceFeatures have{}, want{}; vkGetPhysicalDeviceFeatures(phy_, &have); want.fillModeNonSolid = lines_ = have.fillModeNonSolid; want.largePoints = have.largePoints; want.samplerAnisotropy = 0;
        float prio = 1; VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO}; qi.queueFamilyIndex = family; qi.queueCount = 1; qi.pQueuePriorities = &prio;
        VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO}; di.queueCreateInfoCount = 1; di.pQueueCreateInfos = &qi; di.pEnabledFeatures = &want;
        static const char* const once = "VK_KHR_sampler_mirror_clamp_to_edge"; u32 en = 0; vkEnumerateDeviceExtensionProperties(phy_, nullptr, &en, nullptr); std::vector<VkExtensionProperties> ex(en); vkEnumerateDeviceExtensionProperties(phy_, nullptr, &en, ex.data());
        for (auto& x : ex) if (!std::strcmp(x.extensionName, once)) mirror_once_ = true;
        if (mirror_once_) { di.enabledExtensionCount = 1; di.ppEnabledExtensionNames = &once; }
        check(vkCreateDevice(phy_, &di, nullptr, &dev_), "open the graphics processor");
#undef X
#define X(n) vk##n = reinterpret_cast<PFN_vk##n>(vkGetDeviceProcAddr(dev_, "vk" #n)); if (!vk##n) throw Error("Vulkan here lacks vk" #n);
        DEVICE_FUNCTIONS(X)
#undef X
        vkGetDeviceQueue(dev_, family, 0, &queue_);
        VkCommandPoolCreateInfo ci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO}; ci.queueFamilyIndex = family; ci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT; check(vkCreateCommandPool(dev_, &ci, nullptr, &pool_), "make a command pool");
        VkCommandBufferAllocateInfo ca{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO}; ca.commandPool = pool_; ca.commandBufferCount = 3; check(vkAllocateCommandBuffers(dev_, &ca, cmd_), "make commands");
        VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO}; check(vkCreateFence(dev_, &fi, nullptr, &fence_), "make a fence");
        for (VkFormat f : {VK_FORMAT_D32_SFLOAT_S8_UINT, VK_FORMAT_D24_UNORM_S8_UINT}) { VkFormatProperties p; vkGetPhysicalDeviceFormatProperties(phy_, f, &p); if (p.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) { depth_format_ = f; break; } }

        { VkFormatProperties p; vkGetPhysicalDeviceFormatProperties(phy_, FORMAT[2], &p); filters32_ = p.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT; vkGetPhysicalDeviceFormatProperties(phy_, FORMAT[3], &p); filters1_ = p.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT; vkGetPhysicalDeviceFormatProperties(phy_, FORMAT[2], &p); blends32_ = p.optimalTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT; }
        for (u32 d = 0; d < 3; d++) make_passes(d);
        VkDescriptorSetLayoutBinding lb[spirv::BINDINGS];
        lb[0] = {0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1, VK_SHADER_STAGE_VERTEX_BIT, nullptr}; lb[1] = {1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
        for (u32 i = 0; i < spirv::TEXTURES; i++) lb[2 + i] = {2 + i, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
        for (u32 i = 0; i < spirv::TEXTURES; i++) lb[spirv::VERTEX_TEXTURES + i] = {spirv::VERTEX_TEXTURES + i, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_VERTEX_BIT, nullptr};
        for (u32 i : {spirv::VERTEX_MEMORY, spirv::FRAGMENT_MEMORY}) lb[i] = {i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC, 1, VkShaderStageFlags(i == spirv::VERTEX_MEMORY ? VK_SHADER_STAGE_VERTEX_BIT : VK_SHADER_STAGE_FRAGMENT_BIT), nullptr};
        VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO}; li.bindingCount = spirv::BINDINGS; li.pBindings = lb; check(vkCreateDescriptorSetLayout(dev_, &li, nullptr, &set_layout_), "make a layout");
        VkPushConstantRange pr{VK_SHADER_STAGE_VERTEX_BIT, 0, 32}; VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO}; pl.setLayoutCount = 1; pl.pSetLayouts = &set_layout_; pl.pushConstantRangeCount = 1; pl.pPushConstantRanges = &pr;
        check(vkCreatePipelineLayout(dev_, &pl, nullptr, &layout_), "make a layout");
    }
    void make_passes(u32 much) {
        VkAttachmentDescription at[2]{};
        at[0] = {0, FORMAT[much], VK_SAMPLE_COUNT_1_BIT, VK_ATTACHMENT_LOAD_OP_LOAD, VK_ATTACHMENT_STORE_OP_STORE, VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_DONT_CARE, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL};
        at[1] = {0, depth_format_, VK_SAMPLE_COUNT_1_BIT, VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_DONT_CARE, VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_DONT_CARE, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
        VkAttachmentReference cr{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL}, dr{1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
        VkSubpassDescription sp{}; sp.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS; sp.colorAttachmentCount = 1; sp.pColorAttachments = &cr; sp.pDepthStencilAttachment = &dr;
        const VkPipelineStageFlags depth = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
        VkSubpassDependency dep[2] = {
            {VK_SUBPASS_EXTERNAL, 0, depth | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, depth | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, 0},
            {0, VK_SUBPASS_EXTERNAL, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | depth, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT, 0}};
        VkRenderPassCreateInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO}; rp.attachmentCount = 2; rp.pAttachments = at; rp.subpassCount = 1; rp.pSubpasses = &sp; rp.dependencyCount = 2; rp.pDependencies = dep;
        for (u32 k = 0; k < 4; k++) { // bit 0: start with distances from before; bit 1: keep them afterwards. Pipelines work with any of the four.
            if (k & 1) { at[1].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD; at[1].initialLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL; } else { at[1].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR; at[1].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED; }
            at[1].storeOp = k & 2 ? VK_ATTACHMENT_STORE_OP_STORE : VK_ATTACHMENT_STORE_OP_DONT_CARE; at[1].finalLayout = k & 2 ? VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL : VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
            check(vkCreateRenderPass(dev_, &rp, nullptr, &pass_[much][k]), "make a render pass");
        }
        // With smoothed edges: drawn on a picture with several samples in each pixel, which are averaged at the end.
        for (u32 k = 0; k < 2; k++) if (much < 2 && samples_ok_ & (2u << k)) {
            VkAttachmentDescription ms[3] = {at[0], at[1], at[0]}; ms[0].samples = ms[1].samples = VkSampleCountFlagBits(2u << k);
            ms[0].loadOp = ms[2].loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE; ms[0].storeOp = ms[1].storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE; ms[0].initialLayout = ms[1].initialLayout = ms[2].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            ms[0].finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL; ms[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL; ms[1].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
            VkAttachmentReference rr{2, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL}; VkSubpassDescription s2 = sp; s2.pResolveAttachments = &rr; VkRenderPassCreateInfo r2 = rp; r2.attachmentCount = 3; r2.pAttachments = ms; r2.pSubpasses = &s2;
            for (u32 j = 0; j < 4; j++) { // the same two bits as before
                ms[1].loadOp = j & 1 ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_CLEAR; ms[1].initialLayout = j & 1 ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED; ms[1].storeOp = j & 2 ? VK_ATTACHMENT_STORE_OP_STORE : VK_ATTACHMENT_STORE_OP_DONT_CARE;
                check(vkCreateRenderPass(dev_, &r2, nullptr, &pass_[much][4 + k + j * 2]), "make a render pass");
            }
        }
    }
    void stop() {
        if (dev_) {
            vkDeviceWaitIdle(dev_);
            for (auto& [k, t] : targets_) free(t);
            for (auto& [k, t] : textures_) free(t.im);
            for (auto& c : chunks_) free(c);
            for (auto& a : copy_) for (auto p : a) if (p) vkDestroyPipeline(dev_, p, nullptr);
            for (auto p : far_) if (p) vkDestroyPipeline(dev_, p, nullptr);
            if (far_pass_) vkDestroyRenderPass(dev_, far_pass_, nullptr);
            if (plain_) vkDestroySampler(dev_, plain_, nullptr);
            for (auto& [k, p] : pipelines_) vkDestroyPipeline(dev_, p, nullptr);
            for (auto& [k, m] : modules_) if (m) vkDestroyShaderModule(dev_, m, nullptr);
            for (auto& [k, s] : samplers_) vkDestroySampler(dev_, s, nullptr);
            for (auto p : pools_) vkDestroyDescriptorPool(dev_, p, nullptr);
            if (layout_) vkDestroyPipelineLayout(dev_, layout_, nullptr);
            if (set_layout_) vkDestroyDescriptorSetLayout(dev_, set_layout_, nullptr);
            for (auto& a : pass_) for (auto p : a) if (p) vkDestroyRenderPass(dev_, p, nullptr);
            if (fence_) vkDestroyFence(dev_, fence_, nullptr);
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
    void free(Target& t) {
        for (auto i = waiting_.begin(); i != waiting_.end();) if (i->second.t == &t) i = waiting_.erase(i); else ++i;
        if (t.fb) vkDestroyFramebuffer(dev_, t.fb, nullptr);
        if (t.far_fb) vkDestroyFramebuffer(dev_, t.far_fb, nullptr);
        if (t.depth_only) vkDestroyImageView(dev_, t.depth_only, nullptr);
        free(t.far); free(t.color); free(t.depth); free(t.smooth); free(t.before); free(t.back); free(t.depth_back); }
    // Space for this scene's vertices, uniforms and pictures
    Buffer& take(VkDeviceSize n, VkDeviceSize align, VkDeviceSize& off) {
        for (;; chunk_++) {
            if (chunk_ == chunks_.size()) chunks_.push_back(buffer(std::max(n, CHUNK), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT, 0, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT));
            Buffer& c = chunks_[chunk_]; off = (c.used + align - 1) / align * align;
            if (off + n <= c.size) { c.used = off + n; return c; }
        }
    }
    void move(VkCommandBuffer c, VkImage i, VkImageLayout from, VkImageLayout to, u32 layers) {
        VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER}; bool in = to == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, tex = to == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        b.srcAccessMask = in ? 0 : VK_ACCESS_TRANSFER_WRITE_BIT; b.dstAccessMask = in ? VK_ACCESS_TRANSFER_WRITE_BIT : tex ? VK_ACCESS_SHADER_READ_BIT : VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        b.oldLayout = from; b.newLayout = to; b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED; b.image = i; b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, VK_REMAINING_MIP_LEVELS, 0, layers};
        vkCmdPipelineBarrier(c, in ? VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT : VK_PIPELINE_STAGE_TRANSFER_BIT, in ? VK_PIPELINE_STAGE_TRANSFER_BIT : tex ? VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT : VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
    }
    void depth_move(VkImageLayout from, VkImageLayout to) {
        VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER}; bool in = to == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL; b.srcAccessMask = in ? 0 : VK_ACCESS_TRANSFER_WRITE_BIT; b.dstAccessMask = in ? VK_ACCESS_TRANSFER_WRITE_BIT : VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        b.oldLayout = from; b.newLayout = to; b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED; b.image = target_->depth.i; b.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT, 0, 1, 0, 1};
        vkCmdPipelineBarrier(cmd_[0], in ? VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT : VK_PIPELINE_STAGE_TRANSFER_BIT, in ? VK_PIPELINE_STAGE_TRANSFER_BIT : VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
    }
    void copy_in(VkBuffer b, VkDeviceSize off, VkImage i, u32 w, u32 h, u32 layers, u32 mip = 0) {
        VkBufferImageCopy c{}; c.bufferOffset = off; c.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, mip, 0, layers}; c.imageExtent = {w, h, 1};
        vkCmdCopyBufferToImage(cmd_[0], b, i, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
    }
    Target& target(u32 w, u32 h, u32 samples, u32 much, u32 kept) {
        Target& t = targets_[{w, h, samples, much, kept}]; t.used = scene_n_;
        if (t.fb) return t;
        t.color = image(w, h, FORMAT[much], VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_IMAGE_ASPECT_COLOR_BIT, 1);
        t.depth = image(w, h, depth_format_, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | (samples > 1 ? far_ok_ & samples ? VK_IMAGE_USAGE_SAMPLED_BIT : 0 : VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT), VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT, 1, 1, samples);
        if (samples > 1) { t.smooth = image(w, h, FORMAT[much], VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1, samples); t.before = image(w, h, FORMAT[much], VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_IMAGE_ASPECT_COLOR_BIT, 1); }
        t.back = buffer(VkDeviceSize(w) * h * PIXEL[much], VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_MEMORY_PROPERTY_HOST_CACHED_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
        VkImageView v[3] = {samples > 1 ? t.smooth.v : t.color.v, t.depth.v, t.color.v}; VkFramebufferCreateInfo fi{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO}; fi.renderPass = pass_for(samples); fi.attachmentCount = samples > 1 ? 3 : 2; fi.pAttachments = v; fi.width = w; fi.height = h; fi.layers = 1;
        check(vkCreateFramebuffer(dev_, &fi, nullptr, &t.fb), "make a framebuffer"); return t;
    }
    VkRenderPass pass_for(u32 samples) const { return pass_[much_][samples > 1 ? samples == 2 ? 4 : 5 : 0]; }
    // Starts a picture with smoothed edges from what was there before: that has to be drawn, not copied.
    void draw_before() {
        VkPipeline& p = copy_[much_][samples_ == 4]; if (!p) p = fill_pipeline(COPY_FRAGMENT, sizeof COPY_FRAGMENT, samples_, pass_for(samples_));
        fill(cmd_[1], p, target_->before.v, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, scene_.width, scene_.height);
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
        VkPipeline p{}; VkResult r = vkCreateGraphicsPipelines(dev_, VK_NULL_HANDLE, 1, &gi, nullptr, &p); for (auto x : m) vkDestroyShaderModule(dev_, x, nullptr); check(r, "make a pipeline"); return p;
    }
    void fill(VkCommandBuffer c, VkPipeline p, VkImageView v, VkImageLayout layout, u32 w0, u32 h0) {
        if (!plain_) { VkSamplerCreateInfo i{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO}; i.addressModeU = i.addressModeV = i.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE; check(vkCreateSampler(dev_, &i, nullptr, &plain_), "make a sampler"); }
        VkDescriptorSet s = new_set(); VkDescriptorImageInfo ii{plain_, v, layout}; VkDeviceSize off; Buffer& b = take(16, ubo_align_, off); std::vector<VkWriteDescriptorSet> w; VkDescriptorBufferInfo bi{b.b, 0, 16};
        for (u32 i : {0u, 1u, 2u, spirv::VERTEX_MEMORY, spirv::FRAGMENT_MEMORY}) { VkWriteDescriptorSet x{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}; x.dstSet = s; x.dstBinding = i; x.descriptorCount = 1; x.descriptorType = i == 2 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : i < 2 ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC; x.pImageInfo = &ii; x.pBufferInfo = &bi; w.push_back(x); }
        vkUpdateDescriptorSets(dev_, u32(w.size()), w.data(), 0, nullptr); u32 dyn[4] = {u32(off), u32(off), u32(off), u32(off)}; VkRect2D all{{0, 0}, {w0, h0}};
        vkCmdBindPipeline(c, VK_PIPELINE_BIND_POINT_GRAPHICS, p); vkCmdBindDescriptorSets(c, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 1, &s, 4, dyn); vkCmdSetScissor(c, 0, 1, &all); vkCmdDraw(c, 3, 1, 0, 0);
    }
    // Puts distances that are waiting in the graphics processor into the Vita's memory, when something's about to look at them there.
    static u32 dots_across(u32 samples) { return samples == 4 ? 2 : 1; }
    // A few words from all over the place where the distances go: if they've changed, it's been used for something else since
    u64 sign(const DepthSurface& s, u32 w, u32 h, u32 samples) const {
        const u32 n = depth_size(s, w * dots_across(samples), h * 2); if (!n || !mem_.valid(s.data, n)) return 0;
        const u8* p = mem_.host(s.data, n); u64 v = 1469598103934665603ull; for (u32 i = 0; i + 8 <= n; i += 4096) { u64 x; std::memcpy(&x, p + i, 8); v = (v ^ x) * 1099511628211ull; v ^= v >> 29; } return v | 1;
    }
    void hand_over(u32 at, u32 bytes) {
        for (auto i = waiting_.begin(); i != waiting_.end();) {
            const Waiting w = i->second; if (at >= w.s.data + depth_size(w.s, w.w * dots_across(w.samples), w.h * 2) || w.s.data >= at + bytes) { ++i; continue; }
            i = waiting_.erase(i); if (w.sign && w.sign == sign(w.s, w.w, w.h, w.samples)) lay_out(w);
        }
    }
    void lay_out(const Waiting& a) {
        Target& t = *a.t; const u32 w = a.w * dots_across(a.samples), h = a.h * 2; VkPipeline& p = far_[a.samples == 4];
        if (!far_pass_) {
            VkAttachmentDescription at{0, VK_FORMAT_R32_SFLOAT, VK_SAMPLE_COUNT_1_BIT, VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_STORE, VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_DONT_CARE, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL};
            VkAttachmentReference r{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL}; VkSubpassDescription sp{}; sp.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS; sp.colorAttachmentCount = 1; sp.pColorAttachments = &r;
            VkSubpassDependency dep{0, VK_SUBPASS_EXTERNAL, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT, 0};
            VkRenderPassCreateInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO}; rp.attachmentCount = 1; rp.pAttachments = &at; rp.subpassCount = 1; rp.pSubpasses = &sp; rp.dependencyCount = 1; rp.pDependencies = &dep; check(vkCreateRenderPass(dev_, &rp, nullptr, &far_pass_), "make a render pass");
        }
        if (!p) { const int across = int(dots_across(a.samples)); VkSpecializationMapEntry e{0, 0, 4}; VkSpecializationInfo sp{1, &e, 4, &across}; p = fill_pipeline(DISTANCES_FRAGMENT, sizeof DISTANCES_FRAGMENT, 1, far_pass_, &sp); }
        if (!t.far.i) {
            t.far = image(w, h, VK_FORMAT_R32_SFLOAT, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, VK_IMAGE_ASPECT_COLOR_BIT, 1); t.depth_back = buffer(VkDeviceSize(w) * h * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_MEMORY_PROPERTY_HOST_CACHED_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
            VkFramebufferCreateInfo fi{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO}; fi.renderPass = far_pass_; fi.attachmentCount = 1; fi.pAttachments = &t.far.v; fi.width = w; fi.height = h; fi.layers = 1; check(vkCreateFramebuffer(dev_, &fi, nullptr, &t.far_fb), "make a framebuffer");
            VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO}; vi.image = t.depth.i; vi.viewType = VK_IMAGE_VIEW_TYPE_2D; vi.format = depth_format_; vi.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1}; check(vkCreateImageView(dev_, &vi, nullptr, &t.depth_only), "make an image");
        }
        // This goes ahead of the scene that's being put together: nothing of that has been sent yet.
        VkCommandBuffer c = cmd_[2]; VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO}; bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT; check(vkBeginCommandBuffer(c, &bi), "begin");
        const VkPipelineStageFlags tests = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT; const VkAccessFlags wrote = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER}; b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED; b.image = t.depth.i; b.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT, 0, 1, 0, 1};
        b.oldLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL; b.newLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL; b.srcAccessMask = wrote; b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT; vkCmdPipelineBarrier(c, tests, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
        VkRenderPassBeginInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO}; rp.renderPass = far_pass_; rp.framebuffer = t.far_fb; rp.renderArea.extent = {w, h}; vkCmdBeginRenderPass(c, &rp, VK_SUBPASS_CONTENTS_INLINE);
        VkViewport vp{0, 0, float(w), float(h), 0, 1}; vkCmdSetViewport(c, 0, 1, &vp); fill(c, p, t.depth_only, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL, w, h); vkCmdEndRenderPass(c);
        std::swap(b.oldLayout, b.newLayout); b.srcAccessMask = 0; b.dstAccessMask = wrote | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT; vkCmdPipelineBarrier(c, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, tests, 0, 0, nullptr, 0, nullptr, 1, &b);
        VkBufferImageCopy ic{}; ic.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}; ic.imageExtent = {w, h, 1}; vkCmdCopyImageToBuffer(c, t.far.i, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, t.depth_back.b, 1, &ic);
        VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT}; vkCmdPipelineBarrier(c, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
        check(vkEndCommandBuffer(c), "finish"); send(1, &c); fresh(t.depth_back); store_depth(mem_, a.s, w, h, reinterpret_cast<const float*>(t.depth_back.p));
    }
    void send(u32 n, const VkCommandBuffer* c) {
        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO}; si.commandBufferCount = n; si.pCommandBuffers = c; check(vkQueueSubmit(queue_, 1, &si, fence_), "draw");
        check(vkWaitForFences(dev_, 1, &fence_, VK_TRUE, 60000000000ull) == VK_TIMEOUT ? VK_ERROR_DEVICE_LOST : VK_SUCCESS, "finish drawing"); vkResetFences(dev_, 1, &fence_);
    }
    // Things nobody has used for a while. Nothing is being drawn at this point.
    void tidy() {
        if (textures_.size() > 256) for (auto it = textures_.begin(); it != textures_.end();) { if (it->second.used + 240 < scene_n_) { free(it->second.im); it = textures_.erase(it); } else ++it; }
        if (targets_.size() > 8) for (auto it = targets_.begin(); it != targets_.end();) { if (it->second.used + 240 < scene_n_) { free(it->second); it = targets_.erase(it); } else ++it; }
        if (chunks_.size() > 8) { for (size_t i = 8; i < chunks_.size(); i++) free(chunks_[i]); chunks_.resize(8); }
    }

    // ---- Textures
    Cached& texture(const Texture& t) {
        std::array<u32, 4> key{t.w[1], t.w[2] & ~3u, t.w[3] & ~(3u << 26), (t.w[0] & 0x80000000) | (t.type() == Texture::LinearStrided ? t.stride() : t.mips())};
        Cached& c = textures_[key]; bool first = c.used != scene_n_; c.used = scene_n_;
        if (!first) return c;
        auto all = levels(t); bool cube = t.cube(); u32 faces = cube ? 6 : 1, size = face_bytes(all), whole = size * (faces - 1) + (all.empty() ? 0 : all.back().at + all.back().bytes);
        c.bad = !size || !mem_.valid(t.data(), whole);
        if (c.bad) throw Error(size ? "a texture that isn't in memory" : fmt("texture format %08x isn't handled yet", t.format()));
        hand_over(t.data(), whole);
        u64 sum = hash(mem_.base() + t.data(), whole);
        if (t.base() == 0x94 || t.base() == 0x95) sum ^= hash(mem_.host(t.palette(), t.base() == 0x95 ? 1024 : 64), t.base() == 0x95 ? 1024 : 64);
        if (c.made && c.hash == sum) return c;
        // Not every device can blend between dots of 32-bit floats. Distances are worth keeping exact even so; the rest aren't.
        u32 much = detail(t.base()); if (much == 2 && !filters32_ && t.base() != F3232) much = 1;
        c.blunt = (much == 2 && !filters32_) || (much == 3 && !filters1_);
        bool made = c.im.i != VkImage{}; if (!made) c.im = image(all[0].width, all[0].height, FORMAT[much], VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_IMAGE_ASPECT_COLOR_BIT, faces, u32(all.size()), 1, much == 3 ? one_order(t.swizzle()) : nullptr);
        move(cmd_[0], c.im.i, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, faces);
        for (u32 n = 0; n < all.size(); n++) {
            const Level& l = all[n]; VkDeviceSize off, one = VkDeviceSize(l.width) * l.height; Buffer& b = take(one * PIXEL[much] * faces, 16, off);
            for (u32 f = 0; f < faces; f++) if (!decode(mem_, t, f, l, n, much, b.p + off + one * PIXEL[much] * f)) { c.bad = true; break; }
            copy_in(b.b, off, c.im.i, l.width, l.height, faces, n);
        }
        move(cmd_[0], c.im.i, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, faces);
        if (c.bad) throw Error(fmt("texture format %08x isn't handled yet", t.format()));
        c.hash = sum; c.cube = cube; c.made = true; return c;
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
        static const VkFormat f[10][4] = {
            {VK_FORMAT_R8_UINT, VK_FORMAT_R8G8_UINT, VK_FORMAT_R8G8B8A8_UINT, VK_FORMAT_R8G8B8A8_UINT}, {VK_FORMAT_R8_SINT, VK_FORMAT_R8G8_SINT, VK_FORMAT_R8G8B8A8_SINT, VK_FORMAT_R8G8B8A8_SINT},
            {VK_FORMAT_R16_UINT, VK_FORMAT_R16G16_UINT, VK_FORMAT_R16G16B16A16_UINT, VK_FORMAT_R16G16B16A16_UINT}, {VK_FORMAT_R16_SINT, VK_FORMAT_R16G16_SINT, VK_FORMAT_R16G16B16A16_SINT, VK_FORMAT_R16G16B16A16_SINT},
            {VK_FORMAT_R8_UNORM, VK_FORMAT_R8G8_UNORM, VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_UNORM}, {VK_FORMAT_R8_SNORM, VK_FORMAT_R8G8_SNORM, VK_FORMAT_R8G8B8A8_SNORM, VK_FORMAT_R8G8B8A8_SNORM},
            {VK_FORMAT_R16_UNORM, VK_FORMAT_R16G16_UNORM, VK_FORMAT_R16G16B16A16_UNORM, VK_FORMAT_R16G16B16A16_UNORM}, {VK_FORMAT_R16_SNORM, VK_FORMAT_R16G16_SNORM, VK_FORMAT_R16G16B16A16_SNORM, VK_FORMAT_R16G16B16A16_SNORM},
            {VK_FORMAT_R16_SFLOAT, VK_FORMAT_R16G16_SFLOAT, VK_FORMAT_R16G16B16A16_SFLOAT, VK_FORMAT_R16G16B16A16_SFLOAT}, {VK_FORMAT_R32_SFLOAT, VK_FORMAT_R32G32_SFLOAT, VK_FORMAT_R32G32B32_SFLOAT, VK_FORMAT_R32G32B32A32_SFLOAT}};
        if (format > 9 || !n || n > 4) throw Error(fmt("vertex data of type %u isn't handled yet", format));
        return f[format][n - 1];
    }
    VkShaderModule module(u64 id, const std::function<std::vector<u32>()>& make) {
        auto it = modules_.find(id); if (it != modules_.end()) { if (!it->second) throw Error(why_[id]); return it->second; }
        VkShaderModule& m = modules_[id];
        try {
            auto code = make(); VkShaderModuleCreateInfo i{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO}; i.codeSize = code.size() * 4; i.pCode = code.data();
            VkShaderModule got{}; check(vkCreateShaderModule(dev_, &i, nullptr, &got), "take a shader"); m = got;
        } catch (const std::exception& e) { why_[id] = e.what(); throw; }
        return m;
    }
    VkPipeline pipeline(const Draw& d) {
        const State& s = *d.state; const FragmentProgram& f = *d.fp; const Stencil& a = s.stencil[0]; const Stencil& b = s.stencil[s.two_sided ? 1 : 0]; bool lines = lines_ && s.polygon == 0x28000;
        std::array<u64, 5> key{d.vp->id, f.id, u64(d.primitive >> 26) | u64(s.cull) << 4 | u64(s.depth_func >> 22) << 8 | u64(s.depth_write) << 12 | u64(s.fragment_on) << 13 | u64(lines) << 14 | u64(s.bias_factor || s.bias_units) << 15 | u64(a.func >> 25) << 16 | u64(a.fail) << 20 | u64(a.depth_fail) << 24 | u64(a.pass) << 28 | u64(b.func >> 25) << 32 | u64(b.fail) << 36 | u64(b.depth_fail) << 40 | u64(b.pass) << 44,
            u64(f.blend) | u64(f.mask) << 1 | u64(f.color_func) << 8 | u64(f.alpha_func) << 12 | u64(f.color_src) << 16 | u64(f.color_dst) << 20 | u64(f.alpha_src) << 24 | u64(f.alpha_dst) << 28, samples_ | u64(much_) << 8};
        auto it = pipelines_.find(key); if (it != pipelines_.end()) return it->second;

        std::vector<spirv::Attribute> at; std::vector<VkVertexInputAttributeDescription> va; std::vector<VkVertexInputBindingDescription> vb; std::set<u32> streams;
        for (auto& x : d.vp->attributes) {
            bool is_half = false; for (auto& p : d.vp->code->parameters) if (p.category == gxp::Parameter::Attribute && p.resource == x.reg) is_half = p.type == 1;
            if (x.stream >= d.vp->streams.size()) throw Error("vertex data from nowhere");
            va.push_back({u32(at.size()), x.stream, attribute_format(x.format, x.components), x.offset}); at.push_back({x.reg, x.components, is_half, x.format < 4, (x.format & 1) != 0}); streams.insert(x.stream);
        }
        for (u32 i : streams) vb.push_back({i, d.vp->streams[i].stride, d.vp->streams[i].source >= 2 ? VK_VERTEX_INPUT_RATE_INSTANCE : VK_VERTEX_INPUT_RATE_VERTEX});
        VkPipelineShaderStageCreateInfo st[2]{};
        st[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, module(d.vp->id, [&] { return spirv::vertex(*d.vp->code, at); }), "main", nullptr};
        st[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, module(f.id, [&] { return spirv::fragment(*f.code); }), "main", nullptr};
        VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO}; vi.vertexAttributeDescriptionCount = u32(va.size()); vi.pVertexAttributeDescriptions = va.data(); vi.vertexBindingDescriptionCount = u32(vb.size()); vi.pVertexBindingDescriptions = vb.data();
        static const VkPrimitiveTopology topo[] = {VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_PRIMITIVE_TOPOLOGY_LINE_LIST, VK_PRIMITIVE_TOPOLOGY_POINT_LIST, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN};
        if (d.primitive >> 26 > 4) throw Error("triangles with marked edges aren't handled yet");
        VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO}; ia.topology = topo[d.primitive >> 26];
        VkPipelineViewportStateCreateInfo vs{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO}; vs.viewportCount = vs.scissorCount = 1;
        VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO}; rs.polygonMode = lines ? VK_POLYGON_MODE_LINE : VK_POLYGON_MODE_FILL; rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE; rs.lineWidth = 1; rs.depthBiasEnable = s.bias_factor || s.bias_units;
        rs.cullMode = s.cull == 1 ? VK_CULL_MODE_BACK_BIT : s.cull == 2 ? VK_CULL_MODE_FRONT_BIT : VK_CULL_MODE_NONE;
        VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO}; ms.rasterizationSamples = VkSampleCountFlagBits(samples_);
        // Comparisons come in the same order as Vulkan's; stencil operations nearly do.
        static const VkStencilOp ops[8] = {VK_STENCIL_OP_KEEP, VK_STENCIL_OP_ZERO, VK_STENCIL_OP_REPLACE, VK_STENCIL_OP_INCREMENT_AND_CLAMP, VK_STENCIL_OP_DECREMENT_AND_CLAMP, VK_STENCIL_OP_INVERT, VK_STENCIL_OP_INCREMENT_AND_WRAP, VK_STENCIL_OP_DECREMENT_AND_WRAP};
        auto face = [&](const Stencil& x) { return VkStencilOpState{ops[x.fail & 7], ops[x.pass & 7], ops[x.depth_fail & 7], VkCompareOp(x.func >> 25 & 7), 0, 0, 0}; };
        VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO}; ds.depthTestEnable = VK_TRUE; ds.depthWriteEnable = s.depth_write; ds.depthCompareOp = VkCompareOp(s.depth_func >> 22 & 7); ds.stencilTestEnable = VK_TRUE; ds.front = face(a); ds.back = face(b);
        static const VkBlendFactor bf[12] = {VK_BLEND_FACTOR_ZERO, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_SRC_COLOR, VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR, VK_BLEND_FACTOR_SRC_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, VK_BLEND_FACTOR_DST_COLOR, VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR, VK_BLEND_FACTOR_DST_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA, VK_BLEND_FACTOR_SRC_ALPHA_SATURATE, VK_BLEND_FACTOR_ONE};
        static const VkBlendOp bo[6] = {VK_BLEND_OP_ADD, VK_BLEND_OP_ADD, VK_BLEND_OP_SUBTRACT, VK_BLEND_OP_REVERSE_SUBTRACT, VK_BLEND_OP_MIN, VK_BLEND_OP_MAX};
        VkPipelineColorBlendAttachmentState ba{}; ba.blendEnable = f.blend && (f.color_func || f.alpha_func) && (much_ < 2 || blends32_);
        auto fac = [&](u8 x, bool on, bool src) { return on ? bf[std::min<u8>(x, 11)] : src ? VK_BLEND_FACTOR_ONE : VK_BLEND_FACTOR_ZERO; };
        ba.srcColorBlendFactor = fac(f.color_src, f.color_func, true); ba.dstColorBlendFactor = fac(f.color_dst, f.color_func, false); ba.colorBlendOp = bo[std::min<u8>(f.color_func, 5)];
        ba.srcAlphaBlendFactor = fac(f.alpha_src, f.alpha_func, true); ba.dstAlphaBlendFactor = fac(f.alpha_dst, f.alpha_func, false); ba.alphaBlendOp = bo[std::min<u8>(f.alpha_func, 5)];
        ba.colorWriteMask = s.fragment_on ? VkColorComponentFlags(f.mask >> 1 | (f.mask & 1) << 3) : 0; // SceGxm's order is A, R, G, B
        VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO}; cb.attachmentCount = 1; cb.pAttachments = &ba;
        static const VkDynamicState dy[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_DEPTH_BIAS, VK_DYNAMIC_STATE_STENCIL_REFERENCE, VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK, VK_DYNAMIC_STATE_STENCIL_WRITE_MASK};
        VkPipelineDynamicStateCreateInfo dc{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO}; dc.dynamicStateCount = 6; dc.pDynamicStates = dy;
        VkGraphicsPipelineCreateInfo gi{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO}; gi.stageCount = 2; gi.pStages = st; gi.pVertexInputState = &vi; gi.pInputAssemblyState = &ia; gi.pViewportState = &vs; gi.pRasterizationState = &rs; gi.pMultisampleState = &ms; gi.pDepthStencilState = &ds; gi.pColorBlendState = &cb; gi.pDynamicState = &dc; gi.layout = layout_; gi.renderPass = pass_for(samples_);
        VkPipeline p{}; check(vkCreateGraphicsPipelines(dev_, VK_NULL_HANDLE, 1, &gi, nullptr, &p), "make a pipeline"); pipelines_[key] = p; return p;
    }

    // ---- One draw
    VkDescriptorSet new_set() {
        for (;; pool_i_++) {
            if (pool_i_ == pools_.size()) {
                VkDescriptorPoolSize ps[3] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1024}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC, 1024}, {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1024 * spirv::TEXTURES}};
                VkDescriptorPoolCreateInfo i{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO}; i.maxSets = 512; i.poolSizeCount = 3; i.pPoolSizes = ps; VkDescriptorPool p; check(vkCreateDescriptorPool(dev_, &i, nullptr, &p), "make a pool"); pools_.push_back(p);
            }
            VkDescriptorSetAllocateInfo a{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO}; a.descriptorPool = pools_[pool_i_]; a.descriptorSetCount = 1; a.pSetLayouts = &set_layout_;
            VkDescriptorSet s; if (vkAllocateDescriptorSets(dev_, &a, &s) == VK_SUCCESS) return s;
        }
    }
    std::pair<VkBuffer, u32> uniforms(u32 addr, u32 regs) {
        VkDeviceSize n = std::max(16u, (regs * 4 + 15) & ~15u), off; if (n > ubo_max_) throw Error("a program with more uniforms than this device allows");
        Buffer& b = take(n, ubo_align_, off); std::memset(b.p + off, 0, n);
        if (addr && regs) std::memcpy(b.p + off, mem_.host(addr, regs * 4), regs * 4);
        return {b.b, u32(off)};
    }
    // The buffers that a program reads for itself, one after another as gxp::Program::blocks says.
    std::pair<VkBuffer, u32> blocks(const gxp::Program& p, const u32* from, u32 defaults) {
        if (p.blocks_size > 128 << 20) throw Error("a program with too many uniform buffers");
        VkDeviceSize off; Buffer& b = take(p.blocks_size, ubo_align_, off); std::memset(b.p + off, 0, 16);
        for (auto& k : p.blocks) {
            u32 a = k.index == gxp::Program::DEFAULT_UNIFORMS ? defaults : from && k.index < 14 ? from[k.index] : 0; u8* to = b.p + off + k.at;
            if (!a) std::memset(to, 0, k.size); else std::memcpy(to, mem_.host(a, k.size), k.size);
        }
        return {b.b, u32(off)};
    }
    void put(const Draw& d) {
        VkPipeline p = pipeline(d); const State& s = *d.state; VkCommandBuffer c = cmd_[1];
        // Indices, and the range of vertices they use
        u32 isize = d.index_format ? 4 : 2, lo = ~0u, hi = 0; const u8* idx = mem_.host(d.indices, d.count * isize);
        for (u32 i = 0; i < d.count; i++) { u32 v = 0; std::memcpy(&v, idx + i * isize, isize); lo = std::min(lo, v); hi = std::max(hi, v); }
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
        auto vu = uniforms(d.vertex_uniforms, d.vp->code->default_uniforms), fu = uniforms(d.fragment_uniforms, d.fp->code->default_uniforms);
        auto vm = blocks(*d.vp->code, d.vertex_blocks, d.vertex_uniforms), fm = blocks(*d.fp->code, d.fragment_blocks, d.fragment_uniforms);
        // Textures: those the program names
        std::vector<u64> key{u64(vu.first), u64(fu.first), u64(vm.first), u64(fm.first), d.vp->code->default_uniforms, d.fp->code->default_uniforms, d.vp->code->blocks_size, d.fp->code->blocks_size}; std::vector<VkDescriptorImageInfo> ii; std::vector<u32> units; ii.reserve(32);
        auto need = [&](u32 unit, bool cube, const Texture* from, u32 binding) {
            if (unit >= 16 || !from || std::find(units.begin(), units.end(), binding + unit) != units.end()) return;
            Cached& t = texture(from[unit]); if (t.bad) throw Error("a texture that can't be used"); if (t.cube != cube) throw Error("a cube texture where a flat one should be, or the other way about");
            units.push_back(binding + unit); ii.push_back({sampler(from[unit], t.blunt), t.im.v, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}); key.push_back(binding + unit); key.push_back(u64(ii.back().imageView)); key.push_back(u64(ii.back().sampler)); };
        for (auto& i : d.fp->code->inputs) if (i.coord >= 0) need(i.unit, i.cube, d.textures, 2);
        for (auto& i : d.fp->code->reads) need(i.unit, i.cube, d.textures, 2);
        for (auto& i : d.vp->code->reads) need(i.unit, i.cube, d.vertex_textures, spirv::VERTEX_TEXTURES);
        if (key != set_key_) {
            set_ = new_set(); set_key_ = key; std::vector<VkWriteDescriptorSet> w; VkDescriptorBufferInfo bi[4] = {{vu.first, 0, std::max(16u, (d.vp->code->default_uniforms * 4 + 15) & ~15u)}, {fu.first, 0, std::max(16u, (d.fp->code->default_uniforms * 4 + 15) & ~15u)}, {vm.first, 0, d.vp->code->blocks_size}, {fm.first, 0, d.fp->code->blocks_size}};
            for (u32 i = 0; i < 4; i++) { VkWriteDescriptorSet x{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}; x.dstSet = set_; x.dstBinding = i < 2 ? i : spirv::VERTEX_MEMORY + i - 2; x.descriptorCount = 1; x.descriptorType = i < 2 ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC; x.pBufferInfo = &bi[i]; w.push_back(x); }
            for (u32 i = 0; i < units.size(); i++) { VkWriteDescriptorSet x{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}; x.dstSet = set_; x.dstBinding = units[i]; x.descriptorCount = 1; x.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; x.pImageInfo = &ii[i]; w.push_back(x); }
            vkUpdateDescriptorSets(dev_, u32(w.size()), w.data(), 0, nullptr);
        }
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
        for (int f = 0; f < 2; f++) { const Stencil& x = s.stencil[f && s.two_sided]; auto w = f ? VK_STENCIL_FACE_BACK_BIT : VK_STENCIL_FACE_FRONT_BIT; vkCmdSetStencilReference(c, w, x.ref); vkCmdSetStencilCompareMask(c, w, x.compare); vkCmdSetStencilWriteMask(c, w, x.write); }
        vkCmdDrawIndexed(c, d.count, d.instances, 0, -i32(lo), 0);
    }

    Memory& mem_; std::function<void(const std::string&)> problem_; std::set<std::string> told_; std::string name_; void* lib_ = nullptr;
    VkInstance inst_{}; VkPhysicalDevice phy_{}; VkDevice dev_{}; VkQueue queue_{}; VkCommandPool pool_{}; VkCommandBuffer cmd_[3]{}; VkFence fence_{}; VkRenderPass pass_[3][12]{}; VkDescriptorSetLayout set_layout_{}; VkPipelineLayout layout_{};
    VkPhysicalDeviceMemoryProperties memory_{}; VkFormat depth_format_{}; VkDeviceSize ubo_align_ = 256; u32 ubo_max_ = 16384; float max_bias_ = 2; u32 samples_ok_ = 1; bool mirror_once_ = false; VkPipeline copy_[3][2]{}; u32 much_ = 0; bool filters32_ = false, filters1_ = false, blends32_ = false; VkSampler plain_{}; bool lines_ = false; VkPipeline far_[2]{}; VkRenderPass far_pass_{}; u32 far_ok_ = 0; std::map<u32, Waiting> waiting_; DepthSurface keeps_;
    std::map<std::array<u32, 5>, Target> targets_; std::map<std::array<u32, 4>, Cached> textures_; std::map<u64, VkSampler> samplers_; std::map<u64, VkShaderModule> modules_; std::map<u64, std::string> why_; std::map<std::array<u64, 5>, VkPipeline> pipelines_;
    std::vector<Buffer> chunks_; size_t chunk_ = 0; std::vector<VkDescriptorPool> pools_; size_t pool_i_ = 0;
    Scene scene_; Target* target_ = nullptr; u64 scene_n_ = 0; u32 samples_ = 1; bool open_ = false; VkPipeline bound_pipeline_{}; VkDescriptorSet set_{}; std::vector<u64> set_key_;
};
std::unique_ptr<Renderer> make_renderer(Memory& m, std::function<void(const std::string&)> p) { return std::make_unique<Vulkan>(m, std::move(p)); }
}
