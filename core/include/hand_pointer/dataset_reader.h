#pragma once

#include <array>
#include <cstdint>
#include <istream>
#include <string>

#include "hand_pointer/stereo_frame.h"

namespace hand_pointer {

struct DatasetFrame {
    std::uint64_t frame_number = 0;
    std::int64_t device_timestamp_ns = 0;
    std::int64_t uvc_timestamp_ns = 0;
    // Raw kit trailer values, stored in the frame header so the bright/dark
    // threshold can be re-derived from a recording instead of hard-coded.
    std::uint16_t exposure_us = 0;
    std::uint8_t a_frame_flag = 0;
    std::array<std::uint8_t, kRawStereoFrameBytes> payload{};
};

enum class DatasetReadResult {
    kFrame,
    kEnd,
    kError,
};

class DatasetReader {
public:
    explicit DatasetReader(std::istream& input);

    DatasetReadResult next(DatasetFrame* frame, std::string* error);

private:
    std::istream& input_;
    std::int64_t previous_timestamp_ns_ = 0;
    bool have_previous_timestamp_ = false;
};

}  // namespace hand_pointer
