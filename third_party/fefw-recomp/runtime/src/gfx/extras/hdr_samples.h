// SPDX-License-Identifier: GPL-3.0-or-later
// [hdr] sample_seconds: saves the picture sent to the display every few seconds, unchanged and with the settings it was made with, so that a
// play session can be analyzed afterwards. No frame waits for it: the copy is taken over once the next frame has found the fence signaled, and
// a thread of its own writes the file.
#pragma once
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <memory>
#include <mutex>
#include <thread>

#include "nxrt/extras.h"
#include "nxrt/gfx.h"

namespace nxrt::extras {

class HdrSampler {
public:
    static std::unique_ptr<HdrSampler> create(gfx::Device& device);   // null while sample_seconds is 0
    HdrSampler(gfx::Device& device, double seconds);
    ~HdrSampler();   // the GPU is idle

    // The buffer to copy the frame of `slot` into, null when no sample is due
    VkBuffer begin_copy(uint32_t slot, uint64_t frame, VkExtent2D size, VkFormat format);
    void finish_copy(uint32_t slot);   // the slot's fence is signaled

private:
    enum class State { Idle, Copying, Writing, Stopped };
    struct Sample {
        uint32_t slot = 0;
        uint64_t frame = 0;
        double seconds = 0;
        VkExtent2D size = {};
        VkFormat format = VK_FORMAT_UNDEFINED;
        VkDeviceSize bytes = 0;
        HdrState levels;
        HdrSettings settings;
    };

    bool ensure_buffer(VkDeviceSize bytes);
    void write_samples();
    bool write_sample();

    gfx::Device& device_;
    const std::chrono::duration<double> interval_;
    const std::chrono::steady_clock::time_point start_ = std::chrono::steady_clock::now();
    std::chrono::steady_clock::time_point next_ = start_;
    std::filesystem::path folder_;
    gfx::Buffer buffer_;
    VkDeviceSize buffer_bytes_ = 0;
    Sample sample_;
    std::mutex mutex_;
    std::condition_variable changed_;
    State state_ = State::Idle;
    std::thread writer_;
};

}  // namespace nxrt::extras
