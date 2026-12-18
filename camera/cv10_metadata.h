#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>

namespace hand_pointer {

// CV10 frame trailer: the last 1280 bytes of the interleaved Y8 frame.
//
// Layout per the 6DoF kit protocol (HUAWEI_CV10_EVO/controller/
// kit-6dof-protocol.md) and HwVRGlassLite dm_cam.cpp:
//   0x00 u64  locator device timestamp, nanoseconds
//   0x12 u32  frame number
//   0x16 u16  exposure duration, microseconds
//   0x1c u8   A-frame flag (0 marks an A frame)
//
// 0x16 was previously parsed as a u32 "marker" and required to be non-zero,
// which accepted every short-exposure IR flash frame and never looked at the
// A-frame flag.
constexpr std::size_t kCv10MetadataTimestampOffset = 0x00;
constexpr std::size_t kCv10MetadataFrameNumberOffset = 0x12;
constexpr std::size_t kCv10MetadataExposureOffset = 0x16;
constexpr std::size_t kCv10MetadataAFrameFlagOffset = 0x1C;
constexpr std::size_t kCv10MetadataMinimumBytes = 0x20;

// Ceiling for a believable device timestamp. The module counts nanoseconds
// since its own power-up, so real values are 1e12-1e14; a trailer carrying
// 1.158e18 ns (36.7 years) was seen once and, left unguarded, it poisoned the
// stall detector and made a healthy stream look wedged. Three years is far
// above any real value and far below any garbage one.
constexpr std::int64_t kCv10MaxPlausibleTimestampNs = 100'000'000'000'000'000LL;

// HwVRGlassLite discards frames with 0 < exposure_us <= 500 as IR illuminator
// flash frames; the vendor A/B switch uses > 5000 us to mark A frames. This
// constant classifies frames for reporting only. The capture path records
// every frame with its raw exposure so the threshold can be re-derived from
// measured data instead of being baked in.
constexpr std::uint16_t kCv10BrightFrameExposureUs = 500;

struct Cv10Metadata {
    std::int64_t device_timestamp_ns = 0;
    std::uint32_t frame_number = 0;
    std::uint16_t exposure_us = 0;
    std::uint8_t a_frame_flag = 0;
};

inline bool is_bright_exposure(std::uint16_t exposure_us) {
    return exposure_us > kCv10BrightFrameExposureUs;
}

inline bool is_bright_frame(const Cv10Metadata& metadata) {
    return is_bright_exposure(metadata.exposure_us);
}

std::optional<Cv10Metadata> parse_cv10_metadata(const std::uint8_t* bytes,
                                                std::size_t size);

}  // namespace hand_pointer
