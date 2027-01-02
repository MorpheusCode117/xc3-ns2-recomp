// SPDX-License-Identifier: GPL-3.0-or-later
// Pictures of a play session for an analysis afterwards (hdr_samples.h).
#include "extras/hdr_samples.h"

#include <windows.h>

#include <cstdio>
#include <ctime>
#include <fstream>

#include "extras/hdr_capture.h"
#include "nxrt/config.h"
#include "nxrt/log.h"

namespace nxrt::extras {
namespace {

constexpr const char* kTag = "hdr";
constexpr uint64_t kFreeSpaceKept = 10ull << 30;

const char* get_format_name(VkFormat format) {
    switch (format) {
        case VK_FORMAT_A2B10G10R10_UNORM_PACK32: return "A2B10G10R10";
        case VK_FORMAT_A2R10G10B10_UNORM_PACK32: return "A2R10G10B10";
        case VK_FORMAT_R16G16B16A16_SFLOAT: return "RGBA16F";
        case VK_FORMAT_B8G8R8A8_UNORM:
        case VK_FORMAT_B8G8R8A8_SRGB: return "BGRA8";
        default: return "RGBA8";
    }
}

std::filesystem::path make_folder_name() {
    const std::time_t now = std::time(nullptr);
    std::tm local = {};
    localtime_s(&local, &now);
    char name[32];
    std::strftime(name, sizeof name, "%Y%m%d-%H%M%S", &local);
    return std::filesystem::path("hdr_samples") / name;
}

}  // namespace

std::unique_ptr<HdrSampler> HdrSampler::create(gfx::Device& device) {
    const double seconds = config_get_double("hdr", "sample_seconds", 0.0);
    return seconds > 0.0 ? std::make_unique<HdrSampler>(device, seconds) : nullptr;
}

HdrSampler::HdrSampler(gfx::Device& device, double seconds) : device_(device), interval_(seconds), folder_(make_folder_name()) {
    std::error_code error;
    std::filesystem::create_directories(folder_, error);
    std::ofstream list(folder_ / "samples.csv");
    list << "file,frame,seconds,width,height,format,style,highlight_strength,effect_brightness,scene_precision,paper_white_nits,peak_nits,ui_white_nits,windows_sdr_white_nits\n";
    if (!list) {
        NXLOG_W(kTag, "samples: %s cannot be written, no pictures are saved", folder_.string().c_str());
        state_ = State::Stopped;
        return;
    }
    NXLOG_I(kTag, "samples: a picture every %.1f s into %s", seconds, folder_.string().c_str());
    writer_ = std::thread([this] { write_samples(); });
}

HdrSampler::~HdrSampler() {
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        state_ = State::Stopped;
    }
    changed_.notify_one();
    if (writer_.joinable()) writer_.join();
    if (buffer_) device_.destroy_buffer(buffer_);
}

bool HdrSampler::ensure_buffer(VkDeviceSize bytes) {
    if (buffer_ && buffer_bytes_ == bytes) return true;
    if (buffer_) device_.destroy_buffer(buffer_);
    buffer_bytes_ = bytes;
    return device_.create_buffer(bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, gfx::MemoryUse::Readback, &buffer_, "hdr sample") == VK_SUCCESS;
}

VkBuffer HdrSampler::begin_copy(uint32_t slot, uint64_t frame, VkExtent2D size, VkFormat format) {
    const auto now = std::chrono::steady_clock::now();
    if (now < next_) return VK_NULL_HANDLE;
    const std::lock_guard<std::mutex> lock(mutex_);
    if (state_ != State::Idle) return VK_NULL_HANDLE;
    const uint32_t texel_bytes = capture_bytes_per_pixel(format == VK_FORMAT_R16G16B16A16_SFLOAT ? CaptureFormat::Rgba16F : CaptureFormat::Rgba8);
    const VkDeviceSize bytes = static_cast<VkDeviceSize>(size.width) * size.height * texel_bytes;
    next_ = now + std::chrono::duration_cast<std::chrono::steady_clock::duration>(interval_);
    if (!ensure_buffer(bytes)) return VK_NULL_HANDLE;
    const double seconds = std::chrono::duration<double>(now - start_).count();
    sample_ = {slot, frame, seconds, size, format, bytes, hdr_state(), settings().hdr};
    state_ = State::Copying;
    return buffer_.buffer;
}

void HdrSampler::finish_copy(uint32_t slot) {
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        const bool is_copied = state_ == State::Copying && sample_.slot == slot;
        if (!is_copied) return;
        state_ = State::Writing;
    }
    changed_.notify_one();
}

void HdrSampler::write_samples() {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    std::unique_lock<std::mutex> lock(mutex_);
    while (true) {
        changed_.wait(lock, [this] { return state_ == State::Writing || state_ == State::Stopped; });
        if (state_ == State::Stopped) return;
        lock.unlock();
        const bool is_written = write_sample();
        lock.lock();
        if (state_ == State::Writing) state_ = is_written ? State::Idle : State::Stopped;
    }
}

bool HdrSampler::write_sample() {
    std::error_code error;
    const std::filesystem::space_info space = std::filesystem::space(folder_, error);
    if (!error && space.available < kFreeSpaceKept) {
        NXLOG_W(kTag, "samples: less than 10 GB free on the drive, no more pictures are saved");
        return false;
    }
    char name[32];
    std::snprintf(name, sizeof name, "%07llu.raw", static_cast<unsigned long long>(sample_.frame));
    device_.invalidate_buffer(buffer_);
    std::ofstream picture(folder_ / name, std::ios::binary);
    picture.write(static_cast<const char*>(buffer_.mapped), static_cast<std::streamsize>(sample_.bytes));
    picture.close();
    char line[256];
    std::snprintf(line, sizeof line, "%s,%llu,%.3f,%u,%u,%s,%s,%.2f,%.2f,%s,%.1f,%.1f,%.1f,%.1f\n", name, static_cast<unsigned long long>(sample_.frame), sample_.seconds,
                  sample_.size.width, sample_.size.height, get_format_name(sample_.format), sample_.settings.style == HdrStyle::Vivid ? "vivid" : "accurate",
                  sample_.settings.highlight_strength, sample_.settings.effect_brightness, sample_.settings.scene_precision == ScenePrecision::Full ? "full" : "limited", sample_.levels.paper_white_nits,
                  sample_.levels.peak_nits, sample_.settings.ui_white_nits, sample_.levels.display_sdr_white_nits);
    std::ofstream list(folder_ / "samples.csv", std::ios::app);
    list << line;
    list.close();
    const bool is_written = picture.good() && list.good();
    if (!is_written) NXLOG_W(kTag, "samples: %s could not be written, no more pictures are saved", name);
    return is_written;
}

}  // namespace nxrt::extras
