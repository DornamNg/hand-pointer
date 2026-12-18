#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "hand_pointer/hand_observation.h"
#include "hand_pointer/stereo_frame.h"

namespace hand_pointer {

class SingleViewHandDetector {
public:
    virtual ~SingleViewHandDetector() = default;

    virtual bool detect(const std::uint8_t* y8,
                        int width,
                        int height,
                        int stride,
                        std::int64_t timestamp_ns,
                        std::vector<HandCandidate>* candidates,
                        std::string* error) = 0;

    /// Second attempt on a zoomed crop, aimed by another eye's answer.
    ///
    /// The eyes are independent networks, so one of them can lose a hand the
    /// other still sees -- hand8's right eye does that for 72 consecutive
    /// frames. This is the one hint available in that case: the eye that did
    /// see the hand says where to look, and the rig's baseline says how far to
    /// shift it.
    ///
    /// Best effort by contract: returning false means "no zoomed answer", not a
    /// frame-level failure, so a caller may ignore it. The default is
    /// unsupported, which keeps every other implementation source-compatible.
    virtual bool detect_in_region(const std::uint8_t* y8,
                                  int width,
                                  int height,
                                  int stride,
                                  const Eigen::Vector2d& centre_px,
                                  int size_px,
                                  std::vector<HandCandidate>* candidates,
                                  std::string* error) {
        (void)y8;
        (void)width;
        (void)height;
        (void)stride;
        (void)centre_px;
        (void)size_px;
        (void)candidates;
        (void)error;
        return false;
    }
};

class HandLandmarkBackend {
public:
    virtual ~HandLandmarkBackend() = default;

    virtual bool process(const StereoImage& image,
                         std::vector<HandCandidate>* left_candidates,
                         std::vector<HandCandidate>* right_candidates,
                         std::string* error) = 0;
};

class StereoHandBackend final : public HandLandmarkBackend {
public:
    StereoHandBackend(std::unique_ptr<SingleViewHandDetector> left,
                      std::unique_ptr<SingleViewHandDetector> right);

    bool process(const StereoImage& image,
                 std::vector<HandCandidate>* left_candidates,
                 std::vector<HandCandidate>* right_candidates,
                 std::string* error) override;

private:
    std::unique_ptr<SingleViewHandDetector> left_;
    std::unique_ptr<SingleViewHandDetector> right_;
};

}  // namespace hand_pointer
