#include "dataset_writer.h"

#include <array>

namespace hand_pointer {
namespace {

constexpr std::array<std::uint8_t, 8> kMagic = {
    'H', 'V', 'R', 'Y', '8', 'D', 'S', '2'};

// magic(8) frame_number(8) device_ts(8) uvc_ts(8) payload_size(4)
// exposure_us(2) a_frame_flag(1) reserved(1)
constexpr std::size_t kHeaderBytes = 40;
constexpr std::size_t kExposureOffset = 36;
constexpr std::size_t kAFrameFlagOffset = 38;

void store_u16(std::uint8_t* bytes, std::uint16_t value) {
    bytes[0] = static_cast<std::uint8_t>(value & 0xFF);
    bytes[1] = static_cast<std::uint8_t>((value >> 8) & 0xFF);
}

void store_u32(std::uint8_t* bytes, std::uint32_t value) {
    for (int index = 0; index < 4; ++index) {
        bytes[index] = static_cast<std::uint8_t>(value >> (index * 8));
    }
}

void store_u64(std::uint8_t* bytes, std::uint64_t value) {
    for (int index = 0; index < 8; ++index) {
        bytes[index] = static_cast<std::uint8_t>(value >> (index * 8));
    }
}

bool fail(std::string* error, const char* message) {
    if (error != nullptr) {
        *error = message;
    }
    return false;
}

}  // namespace

DatasetWriter::DatasetWriter(std::ostream& output) : output_(output) {}

bool DatasetWriter::write(const DatasetFrame& frame, std::string* error) {
    if (error != nullptr) {
        error->clear();
    }
    if (have_previous_timestamp_ &&
        frame.device_timestamp_ns < previous_timestamp_ns_) {
        return fail(error, "device timestamp moved backward");
    }

    std::array<std::uint8_t, kHeaderBytes> header{};
    std::copy(kMagic.begin(), kMagic.end(), header.begin());
    store_u64(header.data() + 8, frame.frame_number);
    store_u64(header.data() + 16,
              static_cast<std::uint64_t>(frame.device_timestamp_ns));
    store_u64(header.data() + 24,
              static_cast<std::uint64_t>(frame.uvc_timestamp_ns));
    store_u32(header.data() + 32,
              static_cast<std::uint32_t>(frame.payload.size()));
    store_u16(header.data() + kExposureOffset, frame.exposure_us);
    header[kAFrameFlagOffset] = frame.a_frame_flag;

    output_.write(reinterpret_cast<const char*>(header.data()),
                  static_cast<std::streamsize>(header.size()));
    output_.write(reinterpret_cast<const char*>(frame.payload.data()),
                  static_cast<std::streamsize>(frame.payload.size()));
    if (!output_) {
        return fail(error, "failed to write dataset frame");
    }

    previous_timestamp_ns_ = frame.device_timestamp_ns;
    have_previous_timestamp_ = true;
    return true;
}

}  // namespace hand_pointer
