#include "cv10_metadata.h"

#include <cstring>

namespace hand_pointer {
namespace {

std::uint16_t read_u16(const std::uint8_t* bytes) {
    return static_cast<std::uint16_t>(bytes[0]) |
           static_cast<std::uint16_t>(static_cast<std::uint16_t>(bytes[1])
                                      << 8);
}

std::uint32_t read_u32(const std::uint8_t* bytes) {
    std::uint32_t value = 0;
    for (int index = 0; index < 4; ++index) {
        value |= static_cast<std::uint32_t>(bytes[index]) << (index * 8);
    }
    return value;
}

std::uint64_t read_u64(const std::uint8_t* bytes) {
    std::uint64_t value = 0;
    for (int index = 0; index < 8; ++index) {
        value |= static_cast<std::uint64_t>(bytes[index]) << (index * 8);
    }
    return value;
}

std::int64_t to_int64(std::uint64_t bits) {
    std::int64_t value = 0;
    static_assert(sizeof(value) == sizeof(bits));
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

}  // namespace

std::optional<Cv10Metadata> parse_cv10_metadata(const std::uint8_t* bytes,
                                                std::size_t size) {
    if (bytes == nullptr || size < kCv10MetadataMinimumBytes) {
        return std::nullopt;
    }

    Cv10Metadata metadata;
    metadata.device_timestamp_ns =
        to_int64(read_u64(bytes + kCv10MetadataTimestampOffset));
    metadata.frame_number =
        read_u32(bytes + kCv10MetadataFrameNumberOffset);
    metadata.exposure_us = read_u16(bytes + kCv10MetadataExposureOffset);
    metadata.a_frame_flag = bytes[kCv10MetadataAFrameFlagOffset];

    // Only the timestamp decides whether the trailer is usable. Exposure may
    // legitimately be 0 or very small; dark frames are kept and classified,
    // never silently dropped here.
    //
    // The upper bound matters as much as the lower one. This module derives its
    // timestamp from its own counter, so it lands in the 1e12-1e14 ns range
    // (a boot duration, not an epoch); a frame was observed carrying 1.158e18
    // ns, i.e. 36.7 years. Accepting it poisoned the stall detector's anchor and
    // made every following frame look stale, which is indistinguishable from a
    // wedged UVC stream and cost whole captures before the cause was found.
    // 1e17 ns is three years: far above any real look-ahead, far below a
    // garbage value.
    if (metadata.device_timestamp_ns <= 0 ||
        metadata.device_timestamp_ns > kCv10MaxPlausibleTimestampNs) {
        return std::nullopt;
    }
    return metadata;
}

}  // namespace hand_pointer
