// SPDX-License-Identifier: GPL-3.0-or-later
// Glowing materials and effects on HDR output. XC3 draws both far brighter than white, often more than ten times: a display that clips at white
// shows them white, in HDR they would sit at the display's peak. The tone map cuts every channel at white, so the light above white decides the
// brightness in HDR and nothing else. It is limited in one pass right before the bloom is added: the game has measured the exposure and made the
// bloom from its own light by then, so both are as in SDR.
//
// Three copies of the scene tell what to limit. Right before the lighting, only the glow of the materials (item outlines, lamps, the lines on
// characters) is in it: it ends below twice white. Effects (attacks, sparks, magic) are drawn in one block after the lighting: a copy from before
// them tells how much of each pixel's light is theirs. Small things that stand out from their surroundings (sparks, lightning) keep more of it
// than large ones. Depth of field and motion blur spread glow over its edges: a copy from before them tells how much, and that ends with the glow.
#pragma once
#include "nvn_gpu_internal.h"

namespace nxrt::nvn::be::gpu {

void glow_note_material_target(Texture* t);       // replay, a G-buffer draw: t is the target its glow goes to
bool glow_is_ready(Texture* t);                   // replay, before a draw into colour target t: true = call glow_keep now, with no pass open
void glow_keep(Frame& f, Texture* scene);
void glow_keep_white(Frame& f, Texture* white);   // at the tone map, with no pass open: its 1x1 white level, for the next frame

// replay, before a draw into colour target t: true = call effects_keep_scene now, with no pass open
bool effects_start_with(Texture* t, bool overwrites_all, bool has_depth_test);
void effects_keep_scene(Frame& f, Texture* scene);
bool effects_are_drawn_into(Texture* t);
bool scene_is_unlimited(Texture* t);
void scene_keep_sharp(Frame& f, Texture* scene);   // before the first draw that blurs the scene, with no pass open
// Glow to below twice white, and the effects' brightness above white to the power `effect_strength`. With no pass open.
void scene_limit(Frame& f, Texture* scene, float effect_strength);
// The colour target for the light of shaders with a value of their own (extras::hdr_effect_value), as a colour attachment. is_empty: clear it.
constexpr uint32_t kEffectValueSlot = 7;
constexpr VkFormat kEffectValueFormat = VK_FORMAT_R16G16_SFLOAT;   // the light times the value, the light
VkImageView effects_value_target(Frame& f, Texture* scene, bool& is_empty);

// A draw that subtracts light stops at 0 in R11G11B10F. In a scene kept in float16 this pass does it, with no pass open.
void cut_negative_light(Frame& f, Texture* scene);

}  // namespace nxrt::nvn::be::gpu
