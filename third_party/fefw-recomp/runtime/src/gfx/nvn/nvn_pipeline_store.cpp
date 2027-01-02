// SPDX-License-Identifier: GPL-3.0-or-later
#include "nvn_pipeline_store.h"

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <execution>
#include <filesystem>
#include <utility>

#include <share.h>
#include <zstd.h>

#include "nxrt/log.h"

namespace nxrt::nvn::be::gpu {
namespace {

constexpr const char* kTag = "nvn.pipe";
constexpr char kMagic[8] = {'N', 'X', 'P', 'I', 'P', 'E', 'S', '2'};
constexpr uint32_t kStartsKept = 10;
constexpr size_t kOversizedBytes = 256u << 10;       // another dictionary costs about 500 KiB, the rest of a pipeline rarely this much

struct Header {
    char magic[8];
    PipelineStore::Maker maker;
    uint32_t starts;                                 // 0 in files from before the starts were counted
};

Header make_header(const PipelineStore::Maker& maker, uint32_t starts) {
    Header header = {};
    std::memcpy(header.magic, kMagic, sizeof kMagic);
    header.maker = maker;
    header.starts = starts;
    return header;
}

uint32_t checksum_of(const std::vector<char>& blob) {
    uint64_t hash = blob.size();
    for (size_t at = 0; at < blob.size(); at += 8) {
        uint64_t word = 0;
        std::memcpy(&word, blob.data() + at, std::min<size_t>(8, blob.size() - at));
        hash = (hash ^ word) * 0x9e3779b97f4a7c15ull;
        hash ^= hash >> 29;
    }
    return static_cast<uint32_t>(hash >> 32);
}

constexpr int kWindowLog = 24;       // the base and the blob both fit in the window

std::vector<char> pack(const std::vector<char>& blob, const std::vector<char>& base) {
    const std::unique_ptr<ZSTD_CCtx, decltype(&ZSTD_freeCCtx)> context(ZSTD_createCCtx(), ZSTD_freeCCtx);
    ZSTD_CCtx_setParameter(context.get(), ZSTD_c_compressionLevel, 3);
    ZSTD_CCtx_setParameter(context.get(), ZSTD_c_windowLog, kWindowLog);
    ZSTD_CCtx_setParameter(context.get(), ZSTD_c_enableLongDistanceMatching, 1);
    ZSTD_CCtx_setParameter(context.get(), ZSTD_c_checksumFlag, 1);          // unpacking with another base fails instead of giving wrong bytes
    ZSTD_CCtx_refPrefix(context.get(), base.data(), base.size());
    std::vector<char> packed(ZSTD_compressBound(blob.size()));
    const size_t size = ZSTD_compress2(context.get(), packed.data(), packed.size(), blob.data(), blob.size());
    packed.resize(ZSTD_isError(size) ? 0 : size);
    return packed;
}

bool unpack(const std::vector<char>& packed, const std::vector<char>& base, std::vector<char>& blob) {
    const unsigned long long blob_size = ZSTD_getFrameContentSize(packed.data(), packed.size());
    if (blob_size == ZSTD_CONTENTSIZE_ERROR || blob_size == ZSTD_CONTENTSIZE_UNKNOWN) return false;
    thread_local const std::unique_ptr<ZSTD_DCtx, decltype(&ZSTD_freeDCtx)> context(ZSTD_createDCtx(), ZSTD_freeDCtx);
    ZSTD_DCtx_reset(context.get(), ZSTD_reset_session_only);
    ZSTD_DCtx_setParameter(context.get(), ZSTD_d_windowLogMax, kWindowLog);
    ZSTD_DCtx_refPrefix(context.get(), base.data(), base.size());
    blob.resize(blob_size);
    const size_t size = ZSTD_decompressDCtx(context.get(), blob.data(), blob.size(), packed.data(), packed.size());
    return size == blob.size();
}

bool has_dictionary_of(const std::vector<char>& base, const std::vector<char>& blob, const std::vector<char>& packed) {
    const size_t own_bytes = blob.size() > base.size() ? blob.size() - base.size() : 0;
    return !packed.empty() && packed.size() <= own_bytes + kOversizedBytes;
}

}  // namespace

PipelineStore::Packed PipelineStore::pack_to_best(const std::vector<char>& blob, size_t kind, const Bases& bases) {
    Packed best;
    for (uint32_t step = 0; step < kBases; ++step) {
        const Base& base = bases[(kind + step) % kBases];
        if (!base) continue;
        std::vector<char> packed = pack(blob, *base);
        best.has_fitting_base = has_dictionary_of(*base, blob, packed);
        const bool is_smaller = !packed.empty() && (best.bytes.empty() || packed.size() < best.bytes.size());
        if (is_smaller) {
            best.bytes = std::move(packed);
            best.base_step = step;
        }
        if (best.has_fitting_base) break;
    }
    return best;
}

// Only one program may write: the others get the file for reading.
bool PipelineStore::open_file(const std::string& path, bool writable) {
    const auto reading = std::ios::binary | std::ios::in;
    file_.clear();
    file_.open(path, writable ? reading | std::ios::out : reading, writable ? _SH_DENYWR : _SH_DENYNO);
    writable_ = writable && file_.is_open();
    if (!writable || writable_) return file_.is_open();
    file_.clear();
    file_.open(path, reading, _SH_DENYNO);
    if (file_.is_open()) NXLOG_I(kTag, "pipeline cache: another program writes to %s, this one only reads it", path.c_str());
    return file_.is_open();
}

void PipelineStore::open(const std::string& path, const Maker& maker, bool writable) {
    std::lock_guard<std::mutex> lk(mu_);
    if (file_.is_open() || path.empty()) return;
    const Header wanted = make_header(maker, 1);
    const auto table_bytes = static_cast<std::streamsize>(kSlots * sizeof(Slot));
    path_ = path;
    maker_ = maker;
    start_ = 1;
    used_ = 0;
    is_from_older_version_ = false;
    table_.assign(kSlots, Slot{});
    bases_ = {};

    std::error_code error;
    const bool is_missing = std::filesystem::status(path, error).type() == std::filesystem::file_type::not_found;
    Header found = {};
    open_file(path, writable);
    is_write_denied_ = writable && !writable_ && !is_missing;
    file_.read(reinterpret_cast<char*>(&found), sizeof found);
    file_.read(reinterpret_cast<char*>(table_.data()), table_bytes);
    static_assert(sizeof(Header) == kHeaderBytes && sizeof(Slot) == 24);
    const bool same_maker = file_.good() && std::memcmp(&found, &wanted, offsetof(Header, starts)) == 0;
    bool is_readable = same_maker;                          // every entry is a difference to its base
    if (same_maker) {
        for (const Slot& slot : table_) used_ += slot.key != 0;
        file_.seekg(0, std::ios::end);
        end_ = static_cast<uint64_t>(file_.tellg());
        for (size_t index = 0; index < kBases; ++index) {
            const Slot* slot = slot_of(base_key(index));
            const bool has_base = slot && slot->key != 0;
            if (!has_base) continue;
            std::vector<char> base;
            is_readable &= read_locked(base_key(index), base);
            bases_[index] = std::make_shared<const std::vector<char>>(base);
        }
    }
    if (is_readable) {
        start_ = found.starts + 1;
        is_from_older_version_ = found.starts == 0;
        NXLOG_I(kTag, "pipeline cache: %zu entries, %llu MiB in %s", used_, static_cast<unsigned long long>(end_ >> 20), path.c_str());
        return;
    }

    const bool may_start_again = writable && !is_write_denied_;
    file_.close();
    file_.clear();
    table_.assign(may_start_again ? kSlots : 0, Slot{});
    bases_ = {};
    used_ = 0;
    if (!may_start_again) return;
    file_.open(path, std::ios::binary | std::ios::in | std::ios::out | std::ios::trunc, _SH_DENYWR);
    file_.write(reinterpret_cast<const char*>(&wanted), sizeof wanted);
    file_.write(reinterpret_cast<const char*>(table_.data()), table_bytes);
    file_.flush();
    end_ = kEmptyBytes;
    writable_ = file_.good();
    if (writable_) {
        NXLOG_I(kTag, "pipeline cache: new file %s", path.c_str());
        return;
    }
    NXLOG_W(kTag, "pipeline cache: %s cannot be written", path.c_str());
    file_.close();
    file_.clear();
}

void PipelineStore::close() {
    std::lock_guard<std::mutex> lk(mu_);
    file_.close();
    file_.clear();
    table_ = {};
    bases_ = {};
}

bool PipelineStore::is_open() {
    std::lock_guard<std::mutex> lk(mu_);
    return file_.is_open();
}

bool PipelineStore::is_writable() {
    std::lock_guard<std::mutex> lk(mu_);
    return writable_ && file_.is_open();
}

PipelineStore::Slot* PipelineStore::find_slot(std::vector<Slot>& table, uint64_t key) {
    for (size_t probe = 0; probe < table.size(); ++probe) {
        Slot& slot = table[(key + probe) & (kSlots - 1)];
        if (slot.key == key || slot.key == 0) return &slot;
    }
    return nullptr;
}

bool PipelineStore::contains(uint64_t key) {
    std::lock_guard<std::mutex> lk(mu_);
    const Slot* slot = slot_of(key);
    return slot && slot->key != 0;
}

bool PipelineStore::read_locked(uint64_t key, std::vector<char>& bytes) {
    const Slot* slot = slot_of(key);
    if (!slot || slot->key == 0 || slot->offset + slot->size > end_) return false;
    bytes.resize(slot->size);
    file_.seekg(static_cast<std::streamoff>(slot->offset));
    file_.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    const bool complete = file_.good();
    file_.clear();
    return complete && checksum_of(bytes) == slot->checksum;
}

bool PipelineStore::find(uint64_t key, Kind kind, std::vector<char>& blob) {
    Base base;
    thread_local std::vector<char> packed;
    {
        std::lock_guard<std::mutex> lk(mu_);
        const bool is_read = read_locked(key, packed);
        if (!is_read) return false;
        Slot& slot = *slot_of(key);
        base = bases_[(static_cast<size_t>(kind) + slot.base_step) % kBases];
        note_use_locked(slot);
    }
    return base && unpack(packed, *base, blob);
}

bool PipelineStore::write_locked(uint64_t key, const std::vector<char>& bytes, uint32_t base_step) {
    Slot* slot = slot_of(key);
    if (!slot || bytes.size() >= size_t{1} << 29) return false;
    const bool is_new = slot->key == 0;
    const bool is_last = !is_new && slot->offset + slot->size == end_;
    const bool fits_in_place = !is_new && (is_last || bytes.size() <= slot->size);
    Slot entry;
    entry.key = key;
    entry.offset = fits_in_place ? slot->offset : end_;
    entry.last_start = start_;
    entry.size = static_cast<uint32_t>(bytes.size());
    entry.base_step = base_step;
    entry.is_prepared = is_preparing_ || slot->is_prepared;
    entry.checksum = checksum_of(bytes);
    file_.seekp(static_cast<std::streamoff>(entry.offset));
    file_.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    file_.flush();
    const bool is_written = file_.good();
    file_.clear();
    if (!is_written) return false;
    *slot = entry;
    write_slot_locked(*slot);
    end_ = std::max<uint64_t>(end_, entry.offset + entry.size);
    used_ += is_new;
    return true;
}

void PipelineStore::write_slot_locked(const Slot& slot) {
    const auto index = static_cast<size_t>(&slot - table_.data());
    file_.seekp(static_cast<std::streamoff>(sizeof(Header) + index * sizeof(Slot)));
    file_.write(reinterpret_cast<const char*>(&slot), sizeof slot);
    file_.flush();
    file_.clear();
}

void PipelineStore::write_start_locked() {
    const Header header = make_header(maker_, start_);
    file_.seekp(0);
    file_.write(reinterpret_cast<const char*>(&header), sizeof header);
    file_.clear();
}

void PipelineStore::write_table_locked() {
    file_.seekp(sizeof(Header));
    file_.write(reinterpret_cast<const char*>(table_.data()), static_cast<std::streamsize>(kSlots * sizeof(Slot)));
    file_.flush();
    file_.clear();
}

void PipelineStore::note_use_locked(Slot& slot) {
    const bool is_marked = slot.is_prepared || !is_preparing_;
    const bool is_noted = !writable_ || (slot.last_start == start_ && is_marked);
    if (is_noted) return;
    slot.last_start = start_;
    slot.is_prepared |= is_preparing_;
    write_slot_locked(slot);
}

// False: every base is taken, or it could not be written. True also when another thread has added one since `known` was read.
bool PipelineStore::add_base(const std::vector<char>& blob, size_t kind, const Bases& known) {
    std::lock_guard<std::mutex> lk(mu_);
    if (bases_ != known) return true;
    for (size_t step = 0; step < kBases; ++step) {
        const size_t index = (kind + step) % kBases;
        if (bases_[index]) continue;
        const bool is_written = write_locked(base_key(index), blob, 0);
        if (is_written) bases_[index] = std::make_shared<const std::vector<char>>(blob);
        return is_written;
    }
    return false;
}

void PipelineStore::put(uint64_t key, Kind kind, const std::vector<char>& blob) {
    const size_t own_base = static_cast<size_t>(kind);
    Packed packed;
    Bases bases;
    do {
        {
            std::lock_guard<std::mutex> lk(mu_);
            const bool takes_blob = writable_ && file_.is_open() && key != 0 && !blob.empty();
            if (!takes_blob) return;
            bases = bases_;
        }
        packed = pack_to_best(blob, own_base, bases);
    } while (!packed.has_fitting_base && add_base(blob, own_base, bases));
    if (packed.bytes.empty()) return;
    std::lock_guard<std::mutex> lk(mu_);
    if (file_.is_open()) write_locked(key, packed.bytes, packed.base_step);
}

bool PipelineStore::begin_preparation() {
    std::lock_guard<std::mutex> lk(mu_);
    if (!writable_ || !file_.is_open()) return !is_write_denied_;
    is_preparing_ = true;
    for (Slot& slot : table_) slot.is_prepared = 0;
    write_table_locked();
    return true;
}

void PipelineStore::end_preparation() {
    std::lock_guard<std::mutex> lk(mu_);
    is_preparing_ = false;
}

bool PipelineStore::is_kept(const Slot& slot) const {
    const bool is_base = slot.key <= base_key(kBases - 1);
    return is_base || slot.is_prepared || start_ - slot.last_start <= kStartsKept;
}

// An older version stored some blobs as the difference to a base with another dictionary.
void PipelineStore::repack_oversized(std::vector<Slot>& slots, std::vector<std::vector<char>>& blobs) const {
    std::vector<size_t> oversized;
    for (size_t i = 0; i < slots.size(); ++i) {
        const bool is_base = slots[i].key <= base_key(kBases - 1);
        if (!is_base && blobs[i].size() > kOversizedBytes) oversized.push_back(i);
    }
    std::for_each(std::execution::par, oversized.begin(), oversized.end(), [&](size_t i) {
        auto unpack_as = [&](size_t kind, std::vector<char>& blob) {
            const Base& base = bases_[(kind + slots[i].base_step) % kBases];
            return base && unpack(blobs[i], *base, blob);
        };
        std::vector<char> whole, part;
        const bool is_whole = unpack_as(0, whole);
        const bool is_part = unpack_as(1, part);
        if (is_whole == is_part) return;
        Packed packed = pack_to_best(is_whole ? whole : part, is_whole ? 0 : 1, bases_);
        const bool is_smaller = !packed.bytes.empty() && packed.bytes.size() < blobs[i].size();
        if (!is_smaller) return;
        slots[i].base_step = packed.base_step;
        slots[i].size = static_cast<uint32_t>(packed.bytes.size());
        slots[i].checksum = checksum_of(packed.bytes);
        blobs[i] = std::move(packed.bytes);
    });
}

// The header, a table of its own and the kept blobs, one behind the other. A blob that can't be read is left out, but not a base.
bool PipelineStore::copy_kept_locked(const std::string& path, std::vector<Slot>& kept) {
    constexpr size_t kGroupBytes = 64u << 20;
    std::ofstream copy(path, std::ios::binary | std::ios::trunc);
    std::vector<Slot> table(kSlots);
    copy.seekp(static_cast<std::streamoff>(kEmptyBytes));
    uint64_t end = kEmptyBytes;
    for (size_t next = 0; next < kept.size();) {
        std::vector<Slot> slots;
        std::vector<std::vector<char>> blobs;
        for (size_t group_bytes = 0; next < kept.size() && group_bytes < kGroupBytes; group_bytes += kept[next++].size) {
            std::vector<char> bytes;
            const bool is_read = read_locked(kept[next].key, bytes);
            const bool is_base = kept[next].key <= base_key(kBases - 1);
            if (!is_read && is_base) return false;
            if (!is_read) continue;
            slots.push_back(kept[next]);
            blobs.push_back(std::move(bytes));
        }
        repack_oversized(slots, blobs);
        for (size_t i = 0; i < slots.size(); ++i) {
            slots[i].offset = end;
            end += blobs[i].size();
            *find_slot(table, slots[i].key) = slots[i];
            copy.write(blobs[i].data(), static_cast<std::streamsize>(blobs[i].size()));
        }
    }
    const Header header = make_header(maker_, start_);
    copy.seekp(0);
    copy.write(reinterpret_cast<const char*>(&header), sizeof header);
    copy.write(reinterpret_cast<const char*>(table.data()), static_cast<std::streamsize>(kSlots * sizeof(Slot)));
    copy.close();
    return copy.good();
}

void PipelineStore::trim(const std::unordered_set<uint64_t>& needed) {
    std::lock_guard<std::mutex> lk(mu_);
    if (!writable_ || !file_.is_open()) return;
    std::vector<Slot> kept;
    uint64_t kept_bytes = kEmptyBytes;
    for (Slot& slot : table_) {
        if (slot.key == 0) continue;
        if (needed.contains(slot.key)) slot.last_start = start_;
        if (!is_kept(slot)) continue;
        kept.push_back(slot);
        kept_bytes += slot.size;
    }
    const bool is_wasteful = kept_bytes <= end_ / 10 * 9;
    const bool is_crowded = used_ > kSlots / 4 * 3 && kept.size() < used_;
    const bool needs_copy = is_from_older_version_ || is_wasteful || is_crowded;
    if (!needs_copy) {
        write_start_locked();
        write_table_locked();
        return;
    }
    std::sort(kept.begin(), kept.end(), [](const Slot& a, const Slot& b) { return a.offset < b.offset; });

    const std::string copy_path = path_ + ".new";
    std::error_code error;
    const bool is_copied = copy_kept_locked(copy_path, kept);
    if (is_copied) {
        file_.close();
        std::filesystem::rename(copy_path, path_, error);
        open_file(path_, true);
    }
    const bool is_replaced = is_copied && !error;
    if (!is_replaced) {
        NXLOG_W(kTag, "pipeline cache: %s could not be made smaller, it stays as it is", path_.c_str());
        if (!is_from_older_version_) write_start_locked();
        write_table_locked();
        if (!file_.is_open()) table_ = {};
        std::filesystem::remove(copy_path, error);
        return;
    }
    is_from_older_version_ = false;
    const uint64_t old_end = std::exchange(end_, 0);
    const size_t old_used = std::exchange(used_, 0);
    file_.seekg(sizeof(Header));
    file_.read(reinterpret_cast<char*>(table_.data()), static_cast<std::streamsize>(kSlots * sizeof(Slot)));
    if (!file_.good()) {
        NXLOG_W(kTag, "pipeline cache: %s cannot be read again, it isn't used in this session", path_.c_str());
        file_.close();
        table_ = {};
        return;
    }
    for (const Slot& slot : table_) used_ += slot.key != 0;
    file_.seekg(0, std::ios::end);
    end_ = static_cast<uint64_t>(file_.tellg());
    NXLOG_I(kTag, "pipeline cache: from %llu to %llu MiB, %zu of %zu entries stay", static_cast<unsigned long long>(old_end >> 20), static_cast<unsigned long long>(end_ >> 20), used_, old_used);
}

}  // namespace nxrt::nvn::be::gpu
