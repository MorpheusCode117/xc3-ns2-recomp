// SPDX-License-Identifier: GPL-3.0-or-later
// Glowing materials on HDR output. XC3 writes a material's glow (item outlines, lamps, the lines on characters) into the scene first, often more
// than ten times white: a display that clips at white shows it white, in HDR it would sit at the display's peak. Right before the lighting draws
// into the scene, only the glow is in it, and it is limited there to below twice white. Smoke, motion blur and bloom then work with that.
//
// Effects (attacks, sparks, magic) are drawn in one block after the lighting. A copy of the scene from before them tells how much of each pixel's
// light is theirs, and only that part is limited, right before the bloom is added. Small things that stand out from their surroundings (sparks,
// lightning) keep more of it than large ones. The tone map cuts every channel at white, so the light above
// white decides the brightness in HDR and nothing else: the colours and the bloom stay as in SDR.
#pragma once
#include "nvn_gpu_internal.h"

namespace nxrt::nvn::be::gpu {

void glow_note_material_target(Texture* t);       // replay, a G-buffer draw: t is the target its glow goes to
bool glow_is_ready(Texture* t);                   // replay, before a draw into colour target t: true = call glow_limit now, with no pass open
void glow_limit(Frame& f, Texture* scene);
void glow_keep_white(Frame& f, Texture* white);   // at the tone map, with no pass open: its 1x1 white level, for the next frame

// replay, before a draw into colour target t: true = call effects_keep_scene now, with no pass open
bool effects_start_with(Texture* t, bool overwrites_all, bool has_depth_test);
void effects_keep_scene(Frame& f, Texture* scene);
bool effects_are_drawn_into(Texture* t);
// Brightness above white to the power `strength`, for the effects' share of the scene. With no pass open.
void effects_limit(Frame& f, Texture* scene, float strength);
// The colour target for the light of shaders with a value of their own (extras::hdr_effect_value), as a colour attachment. is_empty: clear it.
constexpr uint32_t kEffectValueSlot = 7;
constexpr VkFormat kEffectValueFormat = VK_FORMAT_R16G16_SFLOAT;   // the light times the value, the light
VkImageView effects_value_target(Frame& f, Texture* scene, bool& is_empty);

// A draw that subtracts light stops at 0 in R11G11B10F. In a scene kept in float16 this pass does it, with no pass open.
void cut_negative_light(Frame& f, Texture* scene);

}  // namespace nxrt::nvn::be::gpu
