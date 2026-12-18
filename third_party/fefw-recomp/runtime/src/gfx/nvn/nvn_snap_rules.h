// SPDX-License-Identifier: GPL-3.0-or-later
// [nvn] mirror_cpu_snapshot: when a copy of a pool's host bytes (a "CPU snapshot", taken while a submission is recorded) may stand in for
// the pool in a GPU read. Pure functions, used by nvn_gpu_pool.cpp (resolve_read, note_gpu_write), so tests/gfx/test_nvn_snap_rules.cpp
// can play the cases against the real rules. See xc1de-ns2-recomp #13.
//
// A snapshot holds the bytes the CPU sees at record time. The pool's host bytes hold a GPU write only after the submission that made it
// has completed, so a snapshot of a page is right for a read only while no GPU write to that page is still in flight; that includes a
// write recorded earlier in the same submission, after the snapshot was taken and cached (Xenoblade Chronicles DE's per-frame storage writes into
// vertex data: a later draw in the same submission served the cached snapshot and drew the old bytes, the xc1de-ns2-recomp #13 "vertex
// explosions"). Those reads go to the pool itself, which the GPU reads in submission order.
#pragma once

#include <cstdint>

namespace nxrt::nvn::snaprule {

// gpu_wr[p]: the serial of the submission that last wrote page p on the GPU (0: never); done: the last completed serial.
inline bool snapshot_servable(const uint64_t* gpu_wr, uint64_t first, uint64_t last, uint64_t done) {
    for (uint64_t p = first; p <= last; ++p)
        if (gpu_wr[p] > done) return false;
    return true;
}

// snap_ser[p]: the serial of the submission that served page p from a snapshot (0: never). A GPU write over such a page in the same
// submission (ser) must make the draws that follow resolve their bindings again: a binding resolved before it still names the snapshot.
inline bool write_hits_snapshot(const uint64_t* snap_ser, uint64_t first, uint64_t last, uint64_t ser) {
    for (uint64_t p = first; p <= last; ++p)
        if (snap_ser[p] == ser) return true;
    return false;
}

}  // namespace nxrt::nvn::snaprule
