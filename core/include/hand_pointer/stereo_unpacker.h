#pragma once

#include <optional>

#include "hand_pointer/stereo_frame.h"

namespace hand_pointer {

class StereoUnpacker {
public:
    static std::optional<StereoImage> unpack(const RawStereoFrame& raw);
};

}  // namespace hand_pointer
