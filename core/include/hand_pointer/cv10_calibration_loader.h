#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

#include "hand_pointer/camera_calibration.h"

namespace hand_pointer {

std::optional<StereoCalibration> parse_cv10_locator_calibration(
    const std::uint8_t* bytes,
    std::size_t size,
    std::string* error);

}  // namespace hand_pointer
