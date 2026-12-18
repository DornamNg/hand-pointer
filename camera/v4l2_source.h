#pragma once

#include <array>
#include <chrono>
#include <cstdint>
#include <string>

#include "hand_pointer/stereo_frame.h"

namespace hand_pointer {

struct CapturedFrame {
    std::array<std::uint8_t, kRawStereoFrameBytes> payload{};
    std::int64_t device_timestamp_ns = 0;
    std::int64_t uvc_timestamp_ns = 0;
    std::uint32_t kernel_sequence = 0;
    std::uint32_t frame_number = 0;
    // Exposure duration reported by the kit trailer. Frames with a short
    // exposure are IR illuminator flashes: still delivered here, so the
    // caller can record and classify them instead of losing the information.
    std::uint16_t exposure_us = 0;
    std::uint8_t a_frame_flag = 0;
    bool bright = false;
};

class V4L2Source {
public:
    V4L2Source() = default;
    ~V4L2Source();

    V4L2Source(const V4L2Source&) = delete;
    V4L2Source& operator=(const V4L2Source&) = delete;

    bool open(const char* path, std::string* error);
    bool capture(std::chrono::milliseconds timeout,
                 CapturedFrame* frame,
                 bool* timed_out,
                 std::string* error);
    void close();

private:
    struct Impl;
    Impl* impl_ = nullptr;
};

}  // namespace hand_pointer
