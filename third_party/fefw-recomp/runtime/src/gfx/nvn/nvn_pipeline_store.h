// SPDX-License-Identifier: GPL-3.0-or-later
// One file of blobs by 64-bit key: the compiled pipelines ([nvn] pipeline_cache).
//
// File: a header with the maker (GPU and driver), a hash table of fixed size, then the blobs. The table is held in memory (6 MiB), so a lookup is one
// probe and one read of that blob; nothing else of the file is loaded. A new blob is written at once: there is no save step. A file of
// another maker is started again; a blob that fails its checksum counts as not there. One program at a time writes, others only read.
//
// A driver cache of one pipeline is 2 MiB on NVIDIA, nearly all of it a dictionary, so a blob is stored as its zstd difference to a base: the
// first blob with that dictionary. Which dictionary the driver takes differs between whole pipelines and shader parts, and between sessions.
//
// The file counts the starts of the game (trim()), and every blob has the number of the last start that needed, read or wrote it. trim() drops
// the blobs no recent start asked for and the gaps that replaced blobs leave. What the last shader preparation made stays until the next one.
#pragma once

#include <array>
#include <cstdint>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_set>
#include <vector>

namespace nxrt::nvn::be::gpu {

class PipelineStore {
public:
    using Maker = std::array<uint32_t, 7>;
    enum class Kind : uint8_t { Whole, Part };
    void open(const std::string& path, const Maker& maker, bool writable);
    void close();
    bool is_open();
    bool is_writable();
    bool contains(uint64_t key);
    bool find(uint64_t key, Kind kind, std::vector<char>& blob);     // false when the key is not there; a reused `blob` keeps its memory
    void put(uint64_t key, Kind kind, const std::vector<char>& blob);
    bool begin_preparation();                                        // blobs found or put until end_preparation() stay, those of the last one may go.
                                                                     // False: the file can't be written, usually because another program does
    void end_preparation();
    void trim(const std::unordered_set<uint64_t>& needed);           // once a start, `needed`: what it may ask for. Writes the file anew once a tenth of it is waste

private:
    using Base = std::shared_ptr<const std::vector<char>>;
    static constexpr size_t kBases = 4;
    using Bases = std::array<Base, kBases>;
    struct Slot {
        uint64_t key = 0;                                 // 0: free
        uint64_t offset : 40 = 0;
        uint64_t last_start : 24 = 0;                     // 0 in files from before the starts were counted
        uint32_t size : 29 = 0;
        uint32_t base_step : 2 = 0;                       // its base is this many after the one of its kind
        uint32_t is_prepared : 1 = 0;
        uint32_t checksum = 0;
    };
    struct Packed {
        std::vector<char> bytes;
        uint32_t base_step = 0;
        bool has_fitting_base = false;
    };
    static constexpr size_t kSlots = size_t{1} << 18;
    static constexpr size_t kHeaderBytes = sizeof(char[8]) + sizeof(Maker) + sizeof(uint32_t);
    static constexpr uint64_t base_key(size_t index) { return 1 + index; }
    static Packed pack_to_best(const std::vector<char>& blob, size_t kind, const Bases& bases);
    static Slot* find_slot(std::vector<Slot>& table, uint64_t key);      // the key's slot or the free one it would take; null when the table is full
    Slot* slot_of(uint64_t key) { return find_slot(table_, key); }
    bool open_file(const std::string& path, bool writable);
    bool read_locked(uint64_t key, std::vector<char>& bytes);
    bool write_locked(uint64_t key, const std::vector<char>& bytes, uint32_t base_step);
    void write_slot_locked(const Slot& slot);
    void write_start_locked();
    void write_table_locked();
    void note_use_locked(Slot& slot);
    bool add_base(const std::vector<char>& blob, size_t kind, const Bases& known);
    bool is_kept(const Slot& slot) const;
    void repack_oversized(std::vector<Slot>& slots, std::vector<std::vector<char>>& blobs) const;
    bool copy_kept_locked(const std::string& path, std::vector<Slot>& kept);

    std::mutex mu_;
    std::fstream file_;
    std::string path_;
    Maker maker_ = {};
    std::vector<Slot> table_;
    Bases bases_;
    uint64_t end_ = 0;
    size_t used_ = 0;
    uint32_t start_ = 0;                                  // the number of this start
    bool writable_ = false;
    bool is_write_denied_ = false;                        // the file is there, but this program was not allowed to write to it
    bool is_from_older_version_ = false;
    bool is_preparing_ = false;

public:
    static constexpr uint64_t kEmptyBytes = kHeaderBytes + kSlots * sizeof(Slot);     // a file without a blob
};

}  // namespace nxrt::nvn::be::gpu
