#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "cv10_metadata.h"
#include "dataset_writer.h"
#include "hand_pointer/dataset_reader.h"

namespace {

int failures = 0;

void check(bool condition, std::string_view message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        ++failures;
    }
}

void put_u16(std::vector<std::uint8_t>* bytes,
             std::size_t offset,
             std::uint16_t value) {
    (*bytes)[offset] = static_cast<std::uint8_t>(value & 0xFF);
    (*bytes)[offset + 1] = static_cast<std::uint8_t>((value >> 8) & 0xFF);
}

void put_u32(std::vector<std::uint8_t>* bytes,
             std::size_t offset,
             std::uint32_t value) {
    for (int index = 0; index < 4; ++index) {
        (*bytes)[offset + index] =
            static_cast<std::uint8_t>(value >> (index * 8));
    }
}

void put_u64(std::vector<std::uint8_t>* bytes,
             std::size_t offset,
             std::uint64_t value) {
    for (int index = 0; index < 8; ++index) {
        (*bytes)[offset + index] =
            static_cast<std::uint8_t>(value >> (index * 8));
    }
}

void test_metadata_offsets_and_validation() {
    // 1_290_000_000_000 ns, 21.5 minutes of uptime. The value this test used
    // to carry (0x11B2C3D4E5F60718) was chosen to look like a busy 64-bit
    // number and is in fact 40 years -- exactly the class of value the
    // plausibility guard exists to reject, so the fixture was testing the
    // guard's failure case and calling it valid.
    constexpr std::uint64_t kDeviceTimestampNs = 1'290'000'000'000ULL;
    std::vector<std::uint8_t> bytes(1280, 0);
    put_u64(&bytes, 0x00, kDeviceTimestampNs);
    put_u32(&bytes, 0x12, 0xFFFFFFFF);
    put_u16(&bytes, 0x16, 21175);
    bytes[0x1C] = 0;

    const auto metadata = hand_pointer::parse_cv10_metadata(bytes.data(),
                                                            bytes.size());
    check(metadata.has_value(), "a valid metadata row is accepted");
    if (metadata.has_value()) {
        check(metadata->device_timestamp_ns ==
                  static_cast<std::int64_t>(kDeviceTimestampNs),
              "device timestamp comes from offset 0x00");
        check(metadata->frame_number == 0xFFFFFFFF,
              "frame number comes from offset 0x12 and may wrap");
        check(metadata->exposure_us == 21175,
              "exposure comes from offset 0x16 as a u16 in microseconds");
        check(metadata->a_frame_flag == 0,
              "A-frame flag comes from offset 0x1c");
        check(hand_pointer::is_bright_frame(*metadata),
              "21175 us is classified as a bright frame");
    }

    // The dark IR flash frame must survive parsing: callers record it and
    // classify it, they do not lose it. This is the regression that used to
    // accept dark frames silently.
    put_u16(&bytes, 0x16, 121);
    const auto dark =
        hand_pointer::parse_cv10_metadata(bytes.data(), bytes.size());
    check(dark.has_value(), "121 us dark frame is still parsed");
    if (dark.has_value()) {
        check(!hand_pointer::is_bright_frame(*dark),
              "121 us is classified as a dark frame");
    }

    // Zero exposure must not invalidate a frame: the old code required a
    // non-zero value at 0x16 and therefore dropped frames for the wrong
    // reason.
    put_u16(&bytes, 0x16, 0);
    check(hand_pointer::parse_cv10_metadata(bytes.data(), bytes.size())
              .has_value(),
          "zero exposure does not invalidate a frame");

    put_u16(&bytes, 0x16, 21175);
    bytes[0x1C] = 1;
    const auto not_a_frame =
        hand_pointer::parse_cv10_metadata(bytes.data(), bytes.size());
    check(not_a_frame.has_value() && not_a_frame->a_frame_flag == 1,
          "non-zero A-frame flag is reported verbatim");

    put_u64(&bytes, 0x00, 0);
    check(!hand_pointer::parse_cv10_metadata(bytes.data(), bytes.size())
               .has_value(),
          "zero timestamp is rejected");

    // The guard's other half. This is the value a real frame carried once and
    // it anchored the stall detector 36.7 years into the future, which cost
    // whole captures before it was found (runbook §9.22). It must be refused
    // at the parser, not compensated for downstream.
    put_u64(&bytes, 0x00, 1'158'000'000'000'000'000ULL);
    check(!hand_pointer::parse_cv10_metadata(bytes.data(), bytes.size())
               .has_value(),
          "a 1.16e18 ns timestamp is rejected as implausible");

    std::fill(bytes.begin(), bytes.end(), 0);
    check(!hand_pointer::parse_cv10_metadata(bytes.data(), bytes.size())
               .has_value(),
          "all-zero metadata is rejected");

    put_u64(&bytes, 0x00, 1234567890);
    put_u16(&bytes, 0x16, 121);
    check(!hand_pointer::parse_cv10_metadata(bytes.data(), 0x1F).has_value(),
          "metadata shorter than the A-frame flag is rejected");
    check(hand_pointer::parse_cv10_metadata(bytes.data(), 0x20).has_value(),
          "a 0x20 byte metadata row is accepted");

    check(!hand_pointer::parse_cv10_metadata(nullptr, bytes.size()).has_value(),
          "null metadata is rejected");
}

void test_writer_reader_round_trip() {
    const auto path = std::filesystem::temp_directory_path() /
                      "hand-pointer-writer-round-trip.hvrds";
    {
        std::ofstream output(path, std::ios::binary | std::ios::trunc);
        hand_pointer::DatasetWriter writer(output);
        hand_pointer::DatasetFrame source;
        source.frame_number = 0xFFFFFFFF;
        source.device_timestamp_ns = 123456789;
        source.uvc_timestamp_ns = 987654321;
        source.exposure_us = 21175;
        source.a_frame_flag = 0;
        source.payload.front() = 0x91;
        source.payload.back() = 0x27;
        std::string error;

        check(writer.write(source, &error), "dataset writer accepts a frame");
    }

    std::ifstream input(path, std::ios::binary);
    hand_pointer::DatasetReader reader(input);
    hand_pointer::DatasetFrame round_trip;
    std::string error;
    check(reader.next(&round_trip, &error) ==
              hand_pointer::DatasetReadResult::kFrame,
          "written dataset frame is readable");
    check(round_trip.frame_number == 0xFFFFFFFF,
          "writer preserves a wrapped frame number");
    check(round_trip.device_timestamp_ns == 123456789,
          "writer preserves device timestamp");
    check(round_trip.uvc_timestamp_ns == 987654321,
          "writer preserves UVC timestamp");
    check(round_trip.exposure_us == 21175,
          "writer preserves exposure duration");
    check(round_trip.a_frame_flag == 0,
          "writer preserves the A-frame flag");
    check(round_trip.payload.front() == 0x91,
          "writer preserves payload start");
    check(round_trip.payload.back() == 0x27,
          "writer preserves payload end");

    const auto size = std::filesystem::file_size(path);
    check(size == 40 + hand_pointer::kRawStereoFrameBytes,
          "frame header is 40 bytes and the payload layout is unchanged");
    std::filesystem::remove(path);
}

void test_writer_rejects_backward_timestamp() {
    std::ostringstream output;
    hand_pointer::DatasetWriter writer(output);
    hand_pointer::DatasetFrame frame;
    frame.device_timestamp_ns = 1000;
    std::string error;
    check(writer.write(frame, &error), "writer accepts first timestamp");
    frame.device_timestamp_ns = 999;
    check(!writer.write(frame, &error), "writer rejects backward timestamp");
    check(error.find("timestamp") != std::string::npos,
          "writer reports backward timestamp");
}

}  // namespace

int main() {
    test_metadata_offsets_and_validation();
    test_writer_reader_round_trip();
    test_writer_rejects_backward_timestamp();

    if (failures != 0) {
        std::cerr << failures << " test(s) failed\n";
        return 1;
    }

    std::cout << "metadata and dataset writer tests passed\n";
    return 0;
}
