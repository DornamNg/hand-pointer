#include "hand_pointer/image_conversion.h"

#include <algorithm>

namespace hand_pointer {

void y8_to_rgb(const std::uint8_t* y8,
               int width,
               int height,
               int source_stride,
               std::uint8_t* rgb,
               int rgb_stride) {
    if (y8 == nullptr || rgb == nullptr || width <= 0 || height <= 0 ||
        source_stride < width || rgb_stride < width * 3) {
        return;
    }

    for (int row = 0; row < height; ++row) {
        const auto* source = y8 + static_cast<std::size_t>(row) * source_stride;
        auto* destination =
            rgb + static_cast<std::size_t>(row) * rgb_stride;
        for (int column = 0; column < width; ++column) {
            const std::uint8_t value = source[column];
            destination[column * 3] = value;
            destination[column * 3 + 1] = value;
            destination[column * 3 + 2] = value;
        }
    }
}

}  // namespace hand_pointer
