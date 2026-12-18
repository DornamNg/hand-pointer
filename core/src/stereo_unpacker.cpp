#include "hand_pointer/stereo_unpacker.h"

#include <algorithm>

namespace hand_pointer {

std::optional<StereoImage> StereoUnpacker::unpack(const RawStereoFrame& raw) {
    if (raw.y8 == nullptr || raw.size != kRawStereoFrameBytes) {
        return std::nullopt;
    }

    StereoImage image;

    for (int row = 0; row < kCameraHeight; ++row) {
        const auto* source =
            raw.y8 + static_cast<std::size_t>(row) * kMetadataWidth;
        auto* left =
            image.left.data() + static_cast<std::size_t>(row) * kCameraStride;
        auto* right =
            image.right.data() + static_cast<std::size_t>(row) * kCameraStride;

        std::copy_n(source, kCameraWidth, left);
        std::copy_n(source + kCameraWidth, kCameraWidth, right);
    }

    std::copy_n(raw.y8 + kImagePlaneBytes * 2, kMetadataBytes,
                image.metadata.begin());
    return image;
}

}  // namespace hand_pointer
