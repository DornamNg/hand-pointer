#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

#include "hand_pointer/dataset_reader.h"

namespace {

int failures = 0;

void check(bool condition, std::string_view message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        ++failures;
    }
}

void append_u16(std::vector<std::uint8_t>* bytes, std::uint16_t value) {
    bytes->push_back(static_cast<std::uint8_t>(value & 0xFF));
    bytes->push_back(static_cast<std::uint8_t>((value >> 8) & 0xFF));
}

void append_u32(std::vector<std::uint8_t>* bytes, std::uint32_t value) {
    for (int shift = 0; shift < 32; shift += 8) {
        bytes->push_back(static_cast<std::uint8_t>(value >> shift));
    }
}

void append_u64(std::vector<std::uint8_t>* bytes, std::uint64_t value) {
    for (int shift = 0; shift < 64; shift += 8) {
        bytes->push_back(static_cast<std::uint8_t>(value >> shift));
    }
}

void append_frame(std::vector<std::uint8_t>* bytes,
                  std::uint64_t frame_number,
                  std::int64_t device_timestamp_ns,
                  std::int64_t uvc_timestamp_ns,
                  std::uint8_t payload_seed,
                  std::uint16_t exposure_us = 21175,
                  std::uint8_t a_frame_flag = 0) {
    bytes->insert(bytes->end(), {'H', 'V', 'R', 'Y', '8', 'D', 'S', '2'});
    append_u64(bytes, frame_number);
    append_u64(bytes, static_cast<std::uint64_t>(device_timestamp_ns));
    append_u64(bytes, static_cast<std::uint64_t>(uvc_timestamp_ns));
    append_u32(bytes, hand_pointer::kRawStereoFrameBytes);
    append_u16(bytes, exposure_us);
    bytes->push_back(a_frame_flag);
    bytes->push_back(0);
    const auto start = bytes->size();
    bytes->resize(start + hand_pointer::kRawStereoFrameBytes);
    (*bytes)[start] = payload_seed;
    (*bytes)[start + hand_pointer::kRawStereoFrameBytes - 1] =
        static_cast<std::uint8_t>(payload_seed + 1);
}

std::filesystem::path write_dataset(
    std::string_view name,
    const std::vector<std::uint8_t>& bytes) {
    const auto path = std::filesystem::temp_directory_path() /
                      (std::string("hand-pointer-") + std::string(name));
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    output.write(reinterpret_cast<const char*>(bytes.data()),
                 static_cast<std::streamsize>(bytes.size()));
    return path;
}

void test_valid_and_duplicate_frame_numbers() {
    std::vector<std::uint8_t> bytes;
    append_frame(&bytes, 7, 1'000, 2'000, 0x11);
    append_frame(&bytes, 7, 1'100, 2'100, 0x22);

    const auto path = write_dataset("valid.hvrds", bytes);
    std::ifstream input(path, std::ios::binary);
    hand_pointer::DatasetReader reader(input);
    hand_pointer::DatasetFrame frame;
    std::string error;

    check(reader.next(&frame, &error) ==
              hand_pointer::DatasetReadResult::kFrame,
          "first dataset frame is read");
    check(frame.frame_number == 7, "first frame number is preserved");
    check(frame.device_timestamp_ns == 1'000,
          "first device timestamp is preserved");
    check(frame.uvc_timestamp_ns == 2'000,
          "first UVC timestamp is preserved");
    check(frame.exposure_us == 21175,
          "first exposure duration is preserved");
    check(frame.a_frame_flag == 0, "first A-frame flag is preserved");
    check(frame.payload.front() == 0x11, "first payload is preserved");

    check(reader.next(&frame, &error) ==
              hand_pointer::DatasetReadResult::kFrame,
          "duplicate frame number is still readable");
    check(frame.frame_number == 7, "duplicate frame number is preserved");
    check(frame.device_timestamp_ns == 1'100,
          "second device timestamp is preserved");
    check(frame.payload.front() == 0x22, "second payload is preserved");

    check(reader.next(&frame, &error) ==
              hand_pointer::DatasetReadResult::kEnd,
          "clean EOF is reported");
    std::filesystem::remove(path);
}

void test_truncated_payload_is_error() {
    std::vector<std::uint8_t> bytes;
    append_frame(&bytes, 1, 1'000, 2'000, 0x33);
    bytes.pop_back();

    const auto path = write_dataset("truncated.hvrds", bytes);
    std::ifstream input(path, std::ios::binary);
    hand_pointer::DatasetReader reader(input);
    hand_pointer::DatasetFrame frame;
    std::string error;

    check(reader.next(&frame, &error) ==
              hand_pointer::DatasetReadResult::kError,
          "truncated payload is rejected");
    check(error.find("payload") != std::string::npos,
          "truncated payload has a clear error");
    std::filesystem::remove(path);
}

void test_backward_timestamp_is_error() {
    std::vector<std::uint8_t> bytes;
    append_frame(&bytes, 1, 1'000, 2'000, 0x44);
    append_frame(&bytes, 2, 900, 2'100, 0x55);

    const auto path = write_dataset("timestamp.hvrds", bytes);
    std::ifstream input(path, std::ios::binary);
    hand_pointer::DatasetReader reader(input);
    hand_pointer::DatasetFrame frame;
    std::string error;

    check(reader.next(&frame, &error) ==
              hand_pointer::DatasetReadResult::kFrame,
          "timestamp test reads its first frame");
    check(reader.next(&frame, &error) ==
              hand_pointer::DatasetReadResult::kError,
          "backward timestamp is rejected");
    check(error.find("timestamp") != std::string::npos,
          "backward timestamp has a clear error");
    std::filesystem::remove(path);
}

void test_dark_frame_is_read_with_its_exposure() {
    std::vector<std::uint8_t> bytes;
    append_frame(&bytes, 11, 5'000, 6'000, 0x77, 121, 1);

    const auto path = write_dataset("dark.hvrds", bytes);
    std::ifstream input(path, std::ios::binary);
    hand_pointer::DatasetReader reader(input);
    hand_pointer::DatasetFrame frame;
    std::string error;

    check(reader.next(&frame, &error) ==
              hand_pointer::DatasetReadResult::kFrame,
          "a short-exposure IR flash frame is still readable");
    check(frame.exposure_us == 121,
          "a short exposure is preserved verbatim");
    check(frame.a_frame_flag == 1, "a non-zero A-frame flag is preserved");
    std::filesystem::remove(path);
}

void test_bad_magic_is_error() {
    std::vector<std::uint8_t> bytes;
    append_frame(&bytes, 1, 1'000, 2'000, 0x66);
    bytes[0] = 'X';

    const auto path = write_dataset("magic.hvrds", bytes);
    std::ifstream input(path, std::ios::binary);
    hand_pointer::DatasetReader reader(input);
    hand_pointer::DatasetFrame frame;
    std::string error;

    check(reader.next(&frame, &error) ==
              hand_pointer::DatasetReadResult::kError,
          "bad magic is rejected");
    check(error.find("magic") != std::string::npos,
          "bad magic has a clear error");
    std::filesystem::remove(path);
}

}  // namespace

int main() {
    test_valid_and_duplicate_frame_numbers();
    test_truncated_payload_is_error();
    test_backward_timestamp_is_error();
    test_dark_frame_is_read_with_its_exposure();
    test_bad_magic_is_error();

    if (failures != 0) {
        std::cerr << failures << " test(s) failed\n";
        return 1;
    }

    std::cout << "dataset reader tests passed\n";
    return 0;
}
