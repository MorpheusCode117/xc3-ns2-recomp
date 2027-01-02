// SPDX-License-Identifier: GPL-3.0-or-later
// Full-screen passes over the scene's light: glowing materials and effects on HDR output, and negative light (nvn_glow_limit.h).
#include "nvn_glow_limit.h"

#include "nvn_hudless.h"
#include "nxrt/log.h"
#include "vk_gauges.h"

#include <algorithm>

namespace nxrt::nvn::be::gpu {
namespace {

constexpr const char* kTag = "glow";

#include "extras/extras_shaders.inc"

enum class EffectStage : uint8_t { Waiting, SceneIsWhole, Uncopied, Drawing, Limited };

struct EffectPush {
    float strength;
    float has_values;
    int32_t block;
};

constexpr uint32_t kBindings = 7;
constexpr uint32_t kLevelBlock = 8;   // pixels, kEffectLevelFrag
constexpr VkFormat kLevelFormat = VK_FORMAT_R16G16_SFLOAT;

struct State {
    Texture* target = nullptr;   // the scene texture the materials of this frame write their glow to
    bool done = false;
    uint64_t frame = 0;
    TrackedImage glow, copy, white;
    bool has_white = false;
    EffectStage stage = EffectStage::Waiting;
    TrackedImage with_effects, values, sharp;
    bool has_values = false, has_sharp = false;
    TrackedImage level, around;
    VkPipeline limit = VK_NULL_HANDLE, measure_level = VK_NULL_HANDLE, measure_around = VK_NULL_HANDLE;
    VkDescriptorSetLayout set_layout = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkFormat format = VK_FORMAT_UNDEFINED;
    bool failed = false;
    VkPipeline cut = VK_NULL_HANDLE;
    bool has_no_cut = false;
};

State& st() {
    static State s;
    return s;
}

VkShaderModule make_module(const uint32_t* code, size_t bytes) {
    VkShaderModuleCreateInfo info = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    info.codeSize = bytes;
    info.pCode = code;
    VkShaderModule module = VK_NULL_HANDLE;
    vkCreateShaderModule(vkdev(), &info, nullptr, &module);
    return module;
}

bool make_layouts(State& s) {
    VkDescriptorSetLayoutBinding bindings[kBindings] = {};
    for (uint32_t i = 0; i < kBindings; ++i) bindings[i] = {i, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo set_info = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    set_info.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR;
    set_info.bindingCount = kBindings;
    set_info.pBindings = bindings;
    if (vkCreateDescriptorSetLayout(vkdev(), &set_info, nullptr, &s.set_layout) != VK_SUCCESS) return false;
    vk_gauge_descriptor_set_layouts().add(1);

    VkPipelineLayoutCreateInfo layout_info = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layout_info.setLayoutCount = 1;
    layout_info.pSetLayouts = &s.set_layout;
    const VkPushConstantRange push = {VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(EffectPush)};
    layout_info.pushConstantRangeCount = 1;
    layout_info.pPushConstantRanges = &push;
    if (vkCreatePipelineLayout(vkdev(), &layout_info, nullptr, &s.layout) != VK_SUCCESS) return false;
    vk_gauge_pipeline_layouts().add(1);
    return true;
}

VkPipelineColorBlendAttachmentState multiply_by_shader() {
    VkPipelineColorBlendAttachmentState multiply = {};
    multiply.blendEnable = VK_TRUE;
    multiply.srcColorBlendFactor = multiply.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
    multiply.dstColorBlendFactor = VK_BLEND_FACTOR_SRC_COLOR;
    multiply.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    multiply.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT;
    return multiply;
}

VkPipelineColorBlendAttachmentState keep_larger() {
    VkPipelineColorBlendAttachmentState larger = multiply_by_shader();
    larger.srcColorBlendFactor = larger.dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
    larger.colorBlendOp = VK_BLEND_OP_MAX;
    return larger;
}

VkPipelineColorBlendAttachmentState replace_all() {
    VkPipelineColorBlendAttachmentState replace = {};
    replace.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    return replace;
}

// A full-screen triangle whose colour is blended with the target
VkPipeline make_pipeline(const State& s, VkFormat format, VkShaderModule fragment, const VkPipelineColorBlendAttachmentState& blending) {
    const VkShaderModule vertex = make_module(kOutVert, sizeof kOutVert);
    VkPipelineShaderStageCreateInfo stages[2] = {{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO}, {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO}};
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vertex;
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = fragment;
    stages[0].pName = stages[1].pName = "main";
    VkPipelineVertexInputStateCreateInfo vertices = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo assembly = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo viewport = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    viewport.viewportCount = viewport.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo raster = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    raster.cullMode = VK_CULL_MODE_NONE;
    raster.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo samples = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    samples.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendStateCreateInfo blend = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    blend.attachmentCount = 1;
    blend.pAttachments = &blending;
    const VkDynamicState dynamic_states[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynamic = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dynamic.dynamicStateCount = 2;
    dynamic.pDynamicStates = dynamic_states;
    VkPipelineRenderingCreateInfo rendering = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    rendering.colorAttachmentCount = 1;
    rendering.pColorAttachmentFormats = &format;
    VkGraphicsPipelineCreateInfo info = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &rendering};
    info.stageCount = 2;
    info.pStages = stages;
    info.pVertexInputState = &vertices;
    info.pInputAssemblyState = &assembly;
    info.pViewportState = &viewport;
    info.pRasterizationState = &raster;
    info.pMultisampleState = &samples;
    info.pColorBlendState = &blend;
    info.pDynamicState = &dynamic;
    info.layout = s.layout;
    VkPipeline pipeline = VK_NULL_HANDLE;
    if (vertex && fragment && vkCreateGraphicsPipelines(vkdev(), VK_NULL_HANDLE, 1, &info, nullptr, &pipeline) == VK_SUCCESS) vk_gauge_pipelines().add(1);
    if (vertex) vkDestroyShaderModule(vkdev(), vertex, nullptr);
    if (fragment) vkDestroyShaderModule(vkdev(), fragment, nullptr);
    return pipeline;
}

bool ensure_pipelines(State& s, VkFormat format) {
    if (s.limit && s.format == format) return true;
    if (s.limit || !device().features().push_descriptor) return false;   // the scene keeps its format
    s.format = format;
    if (!s.layout && !make_layouts(s)) return false;
    s.measure_level = make_pipeline(s, kLevelFormat, make_module(kEffectLevelFrag, sizeof kEffectLevelFrag), replace_all());
    s.measure_around = make_pipeline(s, kLevelFormat, make_module(kEffectAroundFrag, sizeof kEffectAroundFrag), replace_all());
    if (s.measure_level && s.measure_around) s.limit = make_pipeline(s, format, make_module(kEffectLimitFrag, sizeof kEffectLimitFrag), multiply_by_shader());
    return s.limit != VK_NULL_HANDLE;
}

bool ensure_cut(State& s) {
    if (s.cut) return true;
    if (s.has_no_cut || !device().features().push_descriptor) return false;
    if (s.layout || make_layouts(s)) s.cut = make_pipeline(s, VK_FORMAT_R16G16B16A16_SFLOAT, make_module(kNoLightFrag, sizeof kNoLightFrag), keep_larger());
    s.has_no_cut = s.cut == VK_NULL_HANDLE;
    return !s.has_no_cut;
}

// Opens a pass over the whole target, which is in the colour attachment layout
void begin_full_pass(Frame& f, VkImageView target, VkExtent3D size, VkPipeline pipeline) {
    VkRenderingAttachmentInfo attachment = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    attachment.imageView = target;
    attachment.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    attachment.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    VkRenderingInfo rendering = {VK_STRUCTURE_TYPE_RENDERING_INFO};
    rendering.renderArea = {{0, 0}, {size.width, size.height}};
    rendering.layerCount = 1;
    rendering.colorAttachmentCount = 1;
    rendering.pColorAttachments = &attachment;
    vkCmdBeginRendering(f.cb, &rendering);
    vkCmdBindPipeline(f.cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    const VkViewport viewport = {0.0f, 0.0f, static_cast<float>(size.width), static_cast<float>(size.height), 0.0f, 1.0f};
    vkCmdSetViewport(f.cb, 0, 1, &viewport);
    vkCmdSetScissor(f.cb, 0, 1, &rendering.renderArea);
}

// from: in the transfer source layout, to: in the transfer destination layout; leaves `to` readable by shaders
void copy_image(Frame& f, Texture* from, TrackedImage& to, VkExtent3D size) {
    VkImageCopy region = {};
    region.srcSubresource = region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.extent = {size.width, size.height, 1};
    vkCmdCopyImage(f.cb, tex_image(from), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, to.img.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    to.to(f.cb, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
}

// Leaves the scene in the colour attachment layout
void copy_scene(Frame& f, Texture* scene, TrackedImage& copy) {
    tex_transition(scene, f, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    copy.to(f.cb, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    copy_image(f, scene, copy, tex_image_extent(scene, 0));
    tex_transition(scene, f, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
}

bool ensure_scene_copy(Texture* scene, TrackedImage& copy, const char* name) {
    const VkExtent3D size = tex_image_extent(scene, 0);
    return tex_copy_source_ok(scene) && copy.ensure({size.width, size.height}, tex_vk_format(scene), VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, name);
}

// Draws what the pipeline's shader makes of the images (bindings 0, 1, ...; an empty view is a binding it doesn't read)
void draw_full(Frame& f, const State& s, VkImageView target, VkExtent3D size, VkPipeline pipeline, std::initializer_list<VkImageView> views, const EffectPush& push) {
    if (!target) return;
    VkDescriptorImageInfo images[kBindings] = {};
    VkWriteDescriptorSet writes[kBindings] = {};
    uint32_t binding = 0, count = 0;
    for (const VkImageView view : views) {
        const uint32_t slot = binding++;
        if (!view) continue;
        images[count] = {VK_NULL_HANDLE, view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        writes[count].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[count].dstBinding = slot;
        writes[count].descriptorCount = 1;
        writes[count].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
        writes[count].pImageInfo = &images[count];
        ++count;
    }
    begin_full_pass(f, target, size, pipeline);
    vkCmdPushDescriptorSetKHR(f.cb, VK_PIPELINE_BIND_POINT_GRAPHICS, s.layout, 0, count, writes);
    vkCmdPushConstants(f.cb, s.layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof push, &push);
    vkCmdDraw(f.cb, 3, 1, 0, 0);
    vkCmdEndRendering(f.cb);
}

void draw_over_scene(Frame& f, const State& s, Texture* scene, VkPipeline pipeline, std::initializer_list<VkImageView> views, const EffectPush& push) {
    draw_full(f, s, tex_attachment_view(scene, 0, 0, 1, tex_vk_format(scene)), tex_image_extent(scene, 0), pipeline, views, push);
}

uint32_t count_blocks(uint32_t size, uint32_t block) { return (size + block - 1) / block; }

// Leaves in s.around how bright the effects and the glow are around each place; returns the pixels in one of its blocks, 0: there is no image for it
uint32_t measure_surroundings(Frame& f, State& s, VkExtent3D scene, VkImageView before) {
    const VkExtent3D fine = {count_blocks(scene.width, kLevelBlock), count_blocks(scene.height, kLevelBlock), 1};
    const uint32_t block = std::max(1u, (fine.height + 16) / 32);   // about 32 blocks from top to bottom
    const VkExtent3D coarse = {count_blocks(fine.width, block), count_blocks(fine.height, block), 1};
    const VkImageUsageFlags usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    const bool is_ready = s.level.ensure({fine.width, fine.height}, kLevelFormat, usage, "effect level") && s.around.ensure({coarse.width, coarse.height}, kLevelFormat, usage, "effects around");
    if (!is_ready) return 0;
    s.level.to(f.cb, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    draw_full(f, s, s.level.img.view, fine, s.measure_level, {before, s.white.img.view, s.with_effects.img.view, VK_NULL_HANDLE, VK_NULL_HANDLE, s.glow.img.view}, {});
    s.level.to(f.cb, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    s.around.to(f.cb, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    draw_full(f, s, s.around.img.view, coarse, s.measure_around, {VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE, s.level.img.view}, {0.0f, 0.0f, static_cast<int32_t>(block)});
    s.around.to(f.cb, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    return block * kLevelBlock;
}

void start_frame_if_new(State& s) {
    const uint64_t frame = counters().presents.load(std::memory_order_relaxed);
    if (s.frame == frame) return;
    s.frame = frame;
    s.target = nullptr;
    s.done = false;
    s.stage = EffectStage::Waiting;
    s.has_values = s.has_sharp = false;
}

}  // namespace

void glow_note_material_target(Texture* t) {
    State& s = st();
    start_frame_if_new(s);
    const bool is_scene_light = t && t->fmt && t->fmt->vk == VK_FORMAT_B10G11R11_UFLOAT_PACK32;   // the game's format: the image can have more bits
    if (s.target != t && !s.done && is_scene_light) s.target = t;
}

bool glow_is_ready(Texture* t) {
    const State& s = st();
    return t && s.target == t && !s.done && s.has_white && !s.failed;
}

void glow_keep_white(Frame& f, Texture* white) {
    State& s = st();
    const bool is_ready = !s.failed && tex_copy_source_ok(white) &&
                          s.white.ensure({1, 1}, tex_vk_format(white), VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, "glow white level");
    if (!is_ready) return;
    tex_transition(white, f, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    s.white.to(f.cb, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    copy_image(f, white, s.white, {1, 1, 1});
    s.has_white = true;
}

void glow_keep(Frame& f, Texture* scene) {
    State& s = st();
    s.done = true;
    s.failed = !ensure_pipelines(s, tex_vk_format(scene)) || !ensure_scene_copy(scene, s.glow, "glow copy") || !ensure_scene_copy(scene, s.with_effects, "scene copy");
    if (s.failed) NXLOG_W(kTag, "the pass was not made: glowing materials and effects stay as bright as the game's scene has them");
    else copy_scene(f, scene, s.glow);
}

bool scene_is_unlimited(Texture* t) {
    const State& s = st();
    return t && t == s.target && s.done && !s.failed && s.stage != EffectStage::Limited && tex_vk_format(t) == s.format;
}

bool effects_start_with(Texture* t, bool overwrites_all, bool has_depth_test) {
    State& s = st();
    if (!scene_is_unlimited(t)) return false;
    if (overwrites_all && s.stage == EffectStage::Waiting) s.stage = EffectStage::SceneIsWhole;
    return s.stage == EffectStage::SceneIsWhole && has_depth_test;
}

void effects_keep_scene(Frame& f, Texture* scene) {
    State& s = st();
    const bool is_ready = ensure_scene_copy(scene, s.copy, "copy without effects");
    s.stage = is_ready ? EffectStage::Drawing : EffectStage::Uncopied;
    if (is_ready) copy_scene(f, scene, s.copy);
    else NXLOG_W(kTag, "no copy of the scene: effects stay as bright as the game draws them");
}

void scene_keep_sharp(Frame& f, Texture* scene) {
    State& s = st();
    if (s.has_sharp || !ensure_scene_copy(scene, s.sharp, "copy without blur")) return;
    copy_scene(f, scene, s.sharp);
    s.has_sharp = true;
}

bool effects_are_drawn_into(Texture* t) {
    const State& s = st();
    return t && t == s.target && s.stage == EffectStage::Drawing;
}

VkImageView effects_value_target(Frame& f, Texture* scene, bool& is_empty) {
    State& s = st();
    const VkExtent3D size = tex_image_extent(scene, 0);
    if (!s.values.ensure({size.width, size.height}, kEffectValueFormat, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, "effect values")) return VK_NULL_HANDLE;
    s.values.to(f.cb, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    is_empty = !s.has_values;
    s.has_values = true;
    return s.values.img.view;
}

void scene_limit(Frame& f, Texture* scene, float effect_strength) {
    State& s = st();
    const bool has_effects = s.stage == EffectStage::Drawing;
    s.stage = EffectStage::Limited;
    copy_scene(f, scene, s.with_effects);
    const VkImageView before = has_effects ? s.copy.img.view : s.with_effects.img.view;
    const uint32_t block = measure_surroundings(f, s, tex_image_extent(scene, 0), before);
    if (!block) return;
    if (s.has_values) s.values.to(f.cb, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    const VkImageView values = s.has_values ? s.values.img.view : s.white.img.view;
    const VkImageView sharp = s.has_sharp ? s.sharp.img.view : s.with_effects.img.view;
    draw_over_scene(f, s, scene, s.limit, {before, s.white.img.view, s.with_effects.img.view, values, s.around.img.view, s.glow.img.view, sharp},
                    {effect_strength, s.has_values ? 1.0f : 0.0f, static_cast<int32_t>(block)});
}

void cut_negative_light(Frame& f, Texture* scene) {
    State& s = st();
    if (!ensure_cut(s)) return;
    tex_transition(scene, f, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    const VkImageView target = tex_attachment_view(scene, 0, 0, 1, VK_FORMAT_R16G16B16A16_SFLOAT);
    if (!target) return;
    begin_full_pass(f, target, tex_image_extent(scene, 0), s.cut);
    vkCmdDraw(f.cb, 3, 1, 0, 0);
    vkCmdEndRendering(f.cb);
}

}  // namespace nxrt::nvn::be::gpu
