#include "hand_pointer/dataset_reader.h"

#include <array>
#include <cstring>

namespace hand_pointer {
namespace {

constexpr std::array<std::uint8_t, 8> kMagic = {
    'H', 'V', 'R', 'Y', '8', 'D', 'S', '2'};

// magic(8) frame_number(8) device_ts(8) uvc_ts(8) payload_size(4)
// exposure_us(2) a_frame_flag(1) reserved(1)
constexpr std::streamsize kHeaderBytes = 40;
constexpr std::streamsize kExposureOffset = 36;
constexpr std::streamsize kAFrameFlagOffset = 38;

std::uint16_t read_u16(const std::uint8_t* bytes) {
    return static_cast<std::uint16_t>(
        static_cast<std::uint16_t>(bytes[0]) |
        static_cast<std::uint16_t>(static_cast<std::uint16_t>(bytes[1]) << 8));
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

DatasetReadResult fail(std::string* error, const char* message) {
    if (error != nullptr) {
        *error = message;
    }
    return DatasetReadResult::kError;
}

}  // namespace

DatasetReader::DatasetReader(std::istream& input) : input_(input) {}

DatasetReadResult DatasetReader::next(DatasetFrame* frame, std::string* error) {
    if (error != nullptr) {
        error->clear();
    }
    if (frame == nullptr) {
        return fail(error, "dataset frame output is null");
    }

    std::array<std::uint8_t, kHeaderBytes> header{};
    input_.read(reinterpret_cast<char*>(header.data()), kHeaderBytes);
    if (input_.gcount() == 0 && input_.eof()) {
        return DatasetReadResult::kEnd;
    }
    if (input_.gcount() != kHeaderBytes) {
        return fail(error, "truncated dataset header");
    }
    if (!std::equal(kMagic.begin(), kMagic.end(), header.begin())) {
        return fail(error, "dataset magic mismatch");
    }

    const auto frame_number = read_u64(header.data() + 8);
    const auto device_timestamp_ns = to_int64(read_u64(header.data() + 16));
    const auto uvc_timestamp_ns = to_int64(read_u64(header.data() + 24));
    const auto payload_size = read_u32(header.data() + 32);
    const auto exposure_us =
        read_u16(header.data() + kExposureOffset);
    const auto a_frame_flag = header[kAFrameFlagOffset];

    if (payload_size != kRawStereoFrameBytes) {
        return fail(error, "dataset payload size mismatch");
    }
    if (have_previous_timestamp_ &&
        device_timestamp_ns < previous_timestamp_ns_) {
        return fail(error, "device timestamp moved backward");
    }

    input_.read(reinterpret_cast<char*>(frame->payload.data()),
                static_cast<std::streamsize>(frame->payload.size()));
    if (input_.gcount() !=
        static_cast<std::streamsize>(frame->payload.size())) {
        return fail(error, "truncated dataset payload");
    }

    frame->frame_number = frame_number;
    frame->device_timestamp_ns = device_timestamp_ns;
    frame->uvc_timestamp_ns = uvc_timestamp_ns;
    frame->exposure_us = exposure_us;
    frame->a_frame_flag = a_frame_flag;
    previous_timestamp_ns_ = device_timestamp_ns;
    have_previous_timestamp_ = true;
    return DatasetReadResult::kFrame;
}

}  // namespace hand_pointer
