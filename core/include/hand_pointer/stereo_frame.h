#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace hand_pointer {

constexpr int kCameraWidth = 640;
constexpr int kCameraHeight = 480;
constexpr int kCameraStride = kCameraWidth;
constexpr int kMetadataWidth = 1280;
constexpr std::size_t kImagePlaneBytes =
    static_cast<std::size_t>(kCameraStride) * kCameraHeight;
constexpr std::size_t kMetadataBytes = kMetadataWidth;
constexpr std::size_t kRawStereoFrameBytes =
    kImagePlaneBytes * 2 + kMetadataBytes;

struct RawStereoFrame {
    const std::uint8_t* y8 = nullptr;
    std::size_t size = 0;
};

struct StereoImage {
    std::array<std::uint8_t, kImagePlaneBytes> left{};
    std::array<std::uint8_t, kImagePlaneBytes> right{};
    std::array<std::uint8_t, kMetadataBytes> metadata{};
    int width = kCameraWidth;
    int height = kCameraHeight;
    int stride = kCameraStride;
    int64_t device_timestamp_ns = 0;
    std::uint64_t frame_number = 0;
};

}  // namespace hand_pointer
