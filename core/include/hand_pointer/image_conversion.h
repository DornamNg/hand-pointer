#pragma once

#include <cstddef>
#include <cstdint>

namespace hand_pointer {

void y8_to_rgb(const std::uint8_t* y8,
               int width,
               int height,
               int source_stride,
               std::uint8_t* rgb,
               int rgb_stride);

}  // namespace hand_pointer
