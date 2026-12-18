#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string_view>
#include <vector>

#include "hand_pointer/stereo_frame.h"
#include "hand_pointer/stereo_unpacker.h"

namespace {

int failures = 0;

void check(bool condition, std::string_view message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        ++failures;
    }
}

}  // namespace

int main() {
    using hand_pointer::RawStereoFrame;
    using hand_pointer::StereoUnpacker;

    std::vector<std::uint8_t> valid(hand_pointer::kRawStereoFrameBytes, 0);
    for (int row = 0; row < hand_pointer::kCameraHeight; ++row) {
        const auto row_offset =
            static_cast<std::size_t>(row) * hand_pointer::kMetadataWidth;
        valid[row_offset] = static_cast<std::uint8_t>(row);
        valid[row_offset + 1] = 0xA5;
        valid[row_offset + hand_pointer::kCameraWidth] =
            static_cast<std::uint8_t>(255 - row);
        valid[row_offset + hand_pointer::kCameraWidth + 1] = 0x5A;
    }
    valid[hand_pointer::kImagePlaneBytes * 2] = 0x73;

    const auto result = StereoUnpacker::unpack(
        RawStereoFrame{valid.data(), valid.size()});

    check(result.has_value(), "valid frame is unpacked");
    if (result.has_value()) {
        check(result->width == 640, "camera width is 640");
        check(result->height == 480, "camera height is 480");
        check(result->stride == 640, "camera stride is 640");
        check(result->left[0] == 0, "left first pixel is preserved");
        check(result->left[640] == 1,
              "left second row comes from the second interleaved row");
        check(result->right[0] == 255, "right first pixel is preserved");
        check(result->right[640] == 254,
              "right second row comes from the second interleaved row");
        check(result->left[1] == 0xA5, "left row pixels stay contiguous");
        check(result->right[1] == 0x5A, "right row pixels stay contiguous");
        check(result->metadata[0] == 0x73, "metadata first byte is preserved");
    }

    const auto short_frame = StereoUnpacker::unpack(
        RawStereoFrame{valid.data(), valid.size() - 1});
    check(!short_frame.has_value(), "frame one byte short is rejected");

    const auto long_frame = StereoUnpacker::unpack(
        RawStereoFrame{valid.data(), valid.size() + 1});
    check(!long_frame.has_value(), "frame one byte long is rejected");

    const auto empty_frame =
        StereoUnpacker::unpack(RawStereoFrame{nullptr, 0});
    check(!empty_frame.has_value(), "null and empty input is rejected");

    const auto null_with_size = StereoUnpacker::unpack(
        RawStereoFrame{nullptr, hand_pointer::kRawStereoFrameBytes});
    check(!null_with_size.has_value(), "null pointer is rejected");

    if (failures != 0) {
        std::cerr << failures << " test(s) failed\n";
        return 1;
    }

    std::cout << "stereo unpacker tests passed\n";
    return 0;
}
