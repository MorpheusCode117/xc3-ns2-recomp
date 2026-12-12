// SPDX-License-Identifier: GPL-3.0-or-later
// Which Switch face button a pad's physical face button presses (xc3_boot.cpp LiveInput). Header-only so the rule can be
// tested without the runtime (xc3/tests/test_face_map.cpp).
//
// The pad reports its face buttons by POSITION (SDL: south, east, west, north) plus what is printed on each one
// (platform.h GamepadRaw::face_label). The game is a Switch game: its battle arts diamond and QTE prompts are drawn by
// position, with the Switch letters (A right, B bottom, X top, Y left), and the runtime does not redraw them in XC3.
//
// The rule, in order:
//  1. A Nintendo pad (Switch Pro, Joy-Con: kind Switch, or printed B/A on south/east) is the console's own layout, so
//     every face button goes by position. The confirm setting never swaps it.
//  2. [pad] label_abxy = 1 (legacy) goes by what is printed on the button: Xbox A presses Switch A, Xbox X presses
//     Switch X, and so on. It wins over [prompts] style = switch, so an old config that relied on A = A keeps it.
//  3. Otherwise West and North go by position (West = Switch Y, North = Switch X), whatever [prompts] confirm says.
//  4. South and East swap for [prompts] confirm = south (the default) unless the requested style is the Switch one:
//     South presses Switch A (confirm) and East Switch B (cancel). With confirm = east, or style = switch, they go by
//     position too (East = Switch A).
//
// The game's battle state is not read: XC3 3.0.0's "in battle" flag has not been isolated in main (issue #40), so
// rule 4 also applies in battle and QTEs, where the bottom and right buttons then press the diamond's right (A) and
// bottom (B) slots. confirm = east makes the whole diamond positional.
#pragma once

#include <cstdint>

namespace xc3::face_map {

enum Pos : int { kSouth = 0, kEast = 1, kWest = 2, kNorth = 3 };
enum Btn : uint8_t { kA = 0, kB = 1, kX = 2, kY = 3 };   // the order of platform.h face_label

constexpr int kStyleSwitch = 0;    // LivePadConfig::prompt_style (PromptStyle::Switch)
constexpr int kConfirmSouth = 0;   // LivePadConfig::prompt_confirm (ConfirmButton::South)
constexpr int kPadKindSwitch = 3;  // nxrt::input::PadKind::Switch

struct Inputs {
    int prompt_style = 4;          // 0 Switch, 1 Xbox, 2 PlayStation, 3 Keyboard, 4 Auto
    int prompt_confirm = 0;        // 0 South, 1 East
    bool label_abxy = false;
};

// The Switch button that sits where a physical position is: the console's own diamond.
constexpr Btn by_position(int pos) {
    constexpr Btn k[4] = {kB, kA, kY, kX};
    return k[pos & 3];
}

// A Nintendo pad: the kind SDL reports, or the printed labels (B on south, A on east) when the kind is unknown.
constexpr bool nintendo_layout(int pad_kind, const uint8_t face_label[4]) {
    return pad_kind == kPadKindSwitch || (face_label[kSouth] == kB && face_label[kEast] == kA);
}

// True when South/East confirm/cancel swap for this pad (rule 4).
constexpr bool swaps_confirm(const Inputs& in, bool nintendo) {
    return !nintendo && !in.label_abxy && in.prompt_style != kStyleSwitch && in.prompt_confirm == kConfirmSouth;
}

constexpr Btn resolve(int pos, const Inputs& in, int pad_kind, const uint8_t face_label[4]) {
    pos &= 3;
    if (nintendo_layout(pad_kind, face_label)) return by_position(pos);
    if (in.label_abxy) return face_label[pos] < 4 ? static_cast<Btn>(face_label[pos]) : by_position(pos);
    if (pos == kSouth && swaps_confirm(in, false)) return kA;
    if (pos == kEast && swaps_confirm(in, false)) return kB;
    return by_position(pos);
}

struct HeldButtons {
    uint8_t previous = 0;
    Btn mapped[4]{};

    uint8_t poll(uint8_t down, const Inputs& in, int kind, const uint8_t labels[4]) {
        uint8_t result = 0;
        for (int pos = 0; pos < 4; ++pos) {
            const unsigned bit = 1u << pos;
            if (!(down & bit)) continue;
            if (!(previous & bit)) mapped[pos] = resolve(pos, in, kind, labels);
            result |= 1u << mapped[pos];
        }
        previous = down;
        return result;
    }
};

}  // namespace xc3::face_map
