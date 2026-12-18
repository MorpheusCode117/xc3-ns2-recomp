// SPDX-License-Identifier: GPL-3.0-or-later
// [nvn] mirror_cpu_snapshot rules (src/gfx/nvn/nvn_snap_rules.h), played through a model of one 4-page pool block: the CPU writes the
// pool, the replay records a submission (each read is served from a CPU snapshot of the block, cached for the submission, or from the
// pool), and the GPU runs it later in order. xc1de-ns2-recomp #13: Xenoblade Chronicles DE writes per-frame vertex data with a graphics storage write; a draw
// after it in the same submission was served the block snapshot taken before the write (xc1de-ns2-recomp #13, Dunban's hair in the Event
// Theater with [nvn] mirror_capture = 0).
#include <cstdint>
#include <vector>

#include "nvn_snap_rules.h"
#include "test_framework.h"

NXTEST_GROUP(gfx_nvn_snap_rules)

namespace sr = nxrt::nvn::snaprule;

namespace {
constexpr uint32_t kRest = 0x1111;    // what the CPU wrote (rest pose)
constexpr uint32_t kMorph = 0x2222;   // what the GPU's storage write puts there
constexpr uint64_t kPages = 4;        // one snapshot block

struct Sim {
    bool rules = true;                // false: the cache served before this fix (no check on a hit, bindings kept)
    std::vector<uint32_t> pool = std::vector<uint32_t>(kPages, 0);   // one word per page
    std::vector<uint64_t> gpu_wr = std::vector<uint64_t>(kPages, 0), snap_ser = std::vector<uint64_t>(kPages, 0);
    uint64_t completed = 0, recording = 0;
    bool have_snap = false;
    std::vector<uint32_t> snap;       // the block's snapshot in this submission
    struct Ref { bool from_snap = false; uint32_t snap_val = 0; uint64_t page = 0; };
    struct Op { bool write; uint64_t page; uint32_t val; Ref ref; };
    std::vector<Op> ops;
    Ref bound;                        // a vertex binding resolved earlier (draws reuse it until the replay marks bindings dirty)
    bool bound_valid = false;
    std::vector<uint32_t> results;

    void begin() { ++recording; have_snap = false; ops.clear(); bound_valid = false; }
    Ref resolve(uint64_t page) {      // resolve_read of a dynamic page
        Ref r;
        r.page = page;
        if (have_snap) {               // a cache / MRU hit
            if (!rules || sr::snapshot_servable(gpu_wr.data(), page, page, completed)) { r.from_snap = true; r.snap_val = snap[page]; }
            return r;
        }
        if (!sr::snapshot_servable(gpu_wr.data(), 0, kPages - 1, completed)) return r;   // the block has a GPU write in flight: the pool
        snap = pool;
        have_snap = true;
        for (uint64_t p = 0; p < kPages; ++p) snap_ser[p] = recording;
        r.from_snap = true;
        r.snap_val = snap[page];
        return r;
    }
    void draw(uint64_t page) {         // a draw that reads `page` as a vertex buffer through the current binding
        if (!bound_valid || bound.page != page) { bound = resolve(page); bound_valid = true; }
        ops.push_back({false, page, 0, bound});
    }
    void gpu_write(uint64_t page, uint32_t v) {   // a graphics storage write (gpu_wrote / note_gpu_write)
        gpu_wr[page] = recording;
        if (rules && sr::write_hits_snapshot(snap_ser.data(), page, page, recording)) bound_valid = false;   // g_dirty |= kVb
        ops.push_back({true, page, v, {}});
    }
    void end_and_run() {               // the GPU runs the submission in order; its writes land in the pool
        for (const Op& o : ops) {
            if (o.write) pool[o.page] = o.val;
            else results.push_back(o.ref.from_snap ? o.ref.snap_val : pool[o.ref.page]);
        }
        completed = recording;
    }
};
}  // namespace

NXTEST(a_snapshot_is_not_served_over_a_gpu_write_of_the_same_submission) {
    // draw A reads page 1 (snapshot of the block taken), the morph writes page 1, draw B reads page 2 then page 1 (a block cache hit)
    for (const bool rules : {true, false}) {
        Sim s;
        s.rules = rules;
        s.pool[1] = kRest;
        s.begin();
        s.draw(1);
        s.gpu_write(1, kMorph);
        s.draw(2);
        s.draw(1);
        s.end_and_run();
        REQUIRE(s.results.size() == 3);
        CHECK_EQ(s.results[0], kRest);    // before the write: the rest pose is right
        if (rules) CHECK_EQ(s.results[2], kMorph);
        else CHECK_EQ(s.results[2], kRest);   // the old cache: the draw after the morph got the snapshot (the explosion)
    }
}

NXTEST(a_binding_resolved_before_the_gpu_write_is_resolved_again) {
    // draw A and draw B bind the same vertex range; the morph runs between them
    for (const bool rules : {true, false}) {
        Sim s;
        s.rules = rules;
        s.pool[1] = kRest;
        s.begin();
        s.draw(1);
        s.gpu_write(1, kMorph);
        s.draw(1);
        s.end_and_run();
        REQUIRE(s.results.size() == 2);
        if (rules) CHECK_EQ(s.results[1], kMorph);
        else CHECK_EQ(s.results[1], kRest);
    }
}

NXTEST(a_completed_gpu_write_is_in_the_snapshot) {
    Sim s;
    s.pool[1] = kRest;
    s.begin();
    s.gpu_write(1, kMorph);
    s.end_and_run();
    s.begin();                           // the next submission: the write completed, the host bytes hold it
    s.draw(1);
    s.end_and_run();
    REQUIRE(s.results.size() == 1);
    CHECK_EQ(s.results[0], kMorph);
    CHECK(s.snap_ser[1] == s.recording);   // served from a snapshot (the block was servable)
}

NXTEST(a_gpu_write_in_flight_keeps_the_block_in_the_pool) {
    Sim s;
    s.pool[1] = kRest;
    s.begin();
    s.gpu_write(1, kMorph);             // recorded, not run yet
    s.recording++;                       // the next submission is recorded while the first is in flight
    s.have_snap = false;
    s.bound_valid = false;
    s.draw(1);
    s.end_and_run();
    REQUIRE(s.results.size() == 1);
    CHECK_EQ(s.results[0], kMorph);
    CHECK(s.snap_ser[1] == 0);
}
