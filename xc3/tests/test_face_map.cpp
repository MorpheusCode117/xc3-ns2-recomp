// SPDX-License-Identifier: GPL-3.0-or-later
// xc3_face_map.h: which Switch button each physical face button presses (issue #40). Build with -DXC3_BUILD_TESTS=ON
// (target xc3_face_map_tests) or compile this file alone; it exits non-zero on the first wrong answer.
#include <cstdio>

#include "../src/xc3_face_map.h"

using namespace xc3::face_map;

namespace {

constexpr uint8_t kXboxLabels[4] = {kA, kB, kX, kY};       // south A, east B, west X, north Y (PlayStation: cross, circle, square, triangle)
constexpr uint8_t kNintendoLabels[4] = {kB, kA, kY, kX};   // south B, east A, west Y, north X
constexpr int kXbox = 1, kPlayStation = 2, kSwitch = 3, kOther = 0;
constexpr int kStyleXbox = 1, kStyleKeyboard = 3, kStyleAuto = 4;
constexpr int kConfirmEast = 1;

int g_fail = 0;

const char* name(Btn b) {
    static const char* const k[4] = {"A", "B", "X", "Y"};
    return k[b & 3];
}

void expect(const char* what, const Inputs& in, int kind, const uint8_t* labels, Btn s, Btn e, Btn w, Btn n) {
    const Btn want[4] = {s, e, w, n};
    for (int pos = 0; pos < 4; ++pos) {
        const Btn got = resolve(pos, in, kind, labels);
        if (got != want[pos]) {
            static const char* const kPos[4] = {"south", "east", "west", "north"};
            std::printf("FAIL %s: %s pressed Switch %s, want %s\n", what, kPos[pos], name(got), name(want[pos]));
            ++g_fail;
        }
    }
}

}  // namespace

// The positional diamond is the console's own.
static_assert(by_position(kSouth) == kB && by_position(kEast) == kA && by_position(kWest) == kY && by_position(kNorth) == kX);

int main() {
    // Default config ([prompts] style auto, confirm south, [pad] label_abxy 0) on an Xbox pad: A/B swap for confirm, X/Y by
    // position. Before issue #40 West/North followed confirm and went by label (Xbox X = Switch X), transposing the diamond.
    expect("xbox default", Inputs{kStyleAuto, kConfirmSouth, false}, kXbox, kXboxLabels, kA, kB, kY, kX);
    expect("playstation default", Inputs{kStyleAuto, kConfirmSouth, false}, kPlayStation, kXboxLabels, kA, kB, kY, kX);
    expect("xbox style xbox", Inputs{kStyleXbox, kConfirmSouth, false}, kXbox, kXboxLabels, kA, kB, kY, kX);
    expect("keyboard style, pad", Inputs{kStyleKeyboard, kConfirmSouth, false}, kXbox, kXboxLabels, kA, kB, kY, kX);
    expect("generic pad", Inputs{kStyleAuto, kConfirmSouth, false}, kOther, kXboxLabels, kA, kB, kY, kX);

    // confirm = east: the whole diamond by position, on every pad.
    expect("xbox confirm east", Inputs{kStyleAuto, kConfirmEast, false}, kXbox, kXboxLabels, kB, kA, kY, kX);

    // style = switch: no confirm swap, even with the default confirm = south the config file still holds.
    expect("xbox style switch", Inputs{kStyleSwitch, kConfirmSouth, false}, kXbox, kXboxLabels, kB, kA, kY, kX);

    // A physical Switch pad never swaps: its east button is printed A and is the console's A.
    expect("switch pro default", Inputs{kStyleAuto, kConfirmSouth, false}, kSwitch, kNintendoLabels, kB, kA, kY, kX);
    expect("switch pro style xbox", Inputs{kStyleXbox, kConfirmSouth, false}, kSwitch, kNintendoLabels, kB, kA, kY, kX);
    expect("switch pro label_abxy", Inputs{kStyleAuto, kConfirmSouth, true}, kSwitch, kNintendoLabels, kB, kA, kY, kX);
    // Nintendo labels but a kind SDL did not classify (third-party pad): still the console's layout.
    expect("nintendo-labelled other", Inputs{kStyleAuto, kConfirmSouth, false}, kOther, kNintendoLabels, kB, kA, kY, kX);

    // Legacy [pad] label_abxy = 1: every face button by its printed label, whatever confirm or style say.
    expect("xbox label_abxy", Inputs{kStyleAuto, kConfirmSouth, true}, kXbox, kXboxLabels, kA, kB, kX, kY);
    expect("xbox label_abxy confirm east", Inputs{kStyleAuto, kConfirmEast, true}, kXbox, kXboxLabels, kA, kB, kX, kY);
    expect("xbox label_abxy style switch", Inputs{kStyleSwitch, kConfirmSouth, true}, kXbox, kXboxLabels, kA, kB, kX, kY);

    // swaps_confirm is what the F1 text describes.
    if (!swaps_confirm(Inputs{kStyleAuto, kConfirmSouth, false}, false)) { std::printf("FAIL swaps_confirm default\n"); ++g_fail; }
    if (swaps_confirm(Inputs{kStyleAuto, kConfirmSouth, false}, true)) { std::printf("FAIL swaps_confirm nintendo\n"); ++g_fail; }
    if (swaps_confirm(Inputs{kStyleSwitch, kConfirmSouth, false}, false)) { std::printf("FAIL swaps_confirm style switch\n"); ++g_fail; }
    if (swaps_confirm(Inputs{kStyleAuto, kConfirmEast, false}, false)) { std::printf("FAIL swaps_confirm confirm east\n"); ++g_fail; }

    HeldButtons xbox{}, nintendo{};
    const Inputs south{kStyleXbox, kConfirmSouth, false}, east{kStyleXbox, kConfirmEast, false};
    const auto xbox_a = xbox.poll(1, south, kXbox, kXboxLabels);
    const auto switch_b = nintendo.poll(1, south, kSwitch, kNintendoLabels);
    if ((xbox_a | switch_b) != ((1u << kA) | (1u << kB)) ||
        xbox.poll(1, east, kXbox, kXboxLabels) != (1u << kA) ||
        xbox.poll(0, east, kXbox, kXboxLabels) != 0 ||
        xbox.poll(1, east, kXbox, kXboxLabels) != (1u << kB)) {
        std::puts("FAIL simultaneous pads or mapping change while held");
        ++g_fail;
    }
    if (g_fail) {
        std::printf("%d failure(s)\n", g_fail);
        return 1;
    }
    std::printf("face_map: all cases pass\n");
    return 0;
}
