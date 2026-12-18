#include "hand_pointer/hand_backend.h"

#include <thread>
#include <utility>

namespace hand_pointer {

namespace {
/// Side of the square crop handed to the zoom retry.
///
/// Measured, not guessed: on hand8's dropout the same crop recovers 4 frames at
/// 480px, 4 at 640 and *zero* at 320, with the confidence gate at 0.35, with
/// CLAHE and with an unsharp pass. Zooming a hand that already fills a fifth of
/// the detector's 192px input pushes it past the palm detector's anchor scales,
/// so smaller crops make it worse rather than better. 480 is the size that keeps
/// the whole hand in view; it buys two accepted frames, which is why the retry
/// stays behind a switch instead of being the default answer to a dropout.
constexpr int kRetryCropPx = 480;
}  // namespace

StereoHandBackend::StereoHandBackend(
    std::unique_ptr<SingleViewHandDetector> left,
    std::unique_ptr<SingleViewHandDetector> right)
    : left_(std::move(left)), right_(std::move(right)) {}

bool StereoHandBackend::process(
    const StereoImage& image,
    std::vector<HandCandidate>* left_candidates,
    std::vector<HandCandidate>* right_candidates,
    std::string* error) {
    if (!left_ || !right_ || left_candidates == nullptr ||
        right_candidates == nullptr) {
        if (error != nullptr) {
            *error = "stereo hand backend is not configured";
        }
        return false;
    }
    left_candidates->clear();
    right_candidates->clear();

    // The two eyes are separate landmarkers on separate graphs with no shared
    // state, so running them one after the other buys the sum of two latencies
    // where the larger one would do. Each `detect` blocks on its own graph, so
    // the left eye gets a thread of its own and the right eye runs here.
    std::string left_error;
    bool left_ok = false;
    std::thread left_thread([&] {
        left_ok = left_->detect(image.left.data(), image.width, image.height,
                                image.stride, image.device_timestamp_ns,
                                left_candidates, &left_error);
    });
    const bool right_ok =
        right_->detect(image.right.data(), image.width, image.height,
                       image.stride, image.device_timestamp_ns,
                       right_candidates, error);
    left_thread.join();

    if (!left_ok) {
        if (error != nullptr) {
            *error = left_error;
        }
        return false;
    }
    if (!right_ok) {
        return false;
    }

    // One eye saw the hand and the other did not. The eyes are separate
    // networks with no shared state, so this is a normal outcome on a capture
    // where the palm detector's 192px input leaves the hand a dozen pixels
    // wide; it is also the only moment worth spending a second inference on.
    //
    // Where to look in the missing eye is measured, not derived: comparing the
    // two eyes' index tips on hand7 puts the right eye's tip 296px left and
    // 43px above the left eye's, and that offset barely moves while the hand's
    // pixel size goes from 141 to 166px. A depth-proportional disparity would
    // scale with it, so what dominates here is the angle between the two
    // lenses, not the baseline -- one constant serves within a crop.
    //
    // It is a local estimate, valid near the hand: no single translation aligns
    // these two halves anywhere else (whole-frame correlation with this shift is
    // 0.35, against 0.18 without it).
    const Eigen::Vector2d kRightEyeOffset{-296.0, -43.0};
    const auto retry = [&](SingleViewHandDetector* detector,
                           const std::uint8_t* pixels,
                           const HandCandidate& hint,
                           const Eigen::Vector2d& offset,
                           std::vector<HandCandidate>* out) {
        // Centre on the palm, not the index tip: the tip sits at the top edge of
        // the hand, and a crop centred there cuts the palm off at the bottom --
        // which is a shape the palm detector refuses. The wrist and the two
        // finger roots bracket the palm on every frame.
        const Eigen::Vector2d palm =
            (hint.landmarks_px[static_cast<std::size_t>(
                 HandLandmarkIndex::kWrist)] +
             hint.landmarks_px[static_cast<std::size_t>(
                 HandLandmarkIndex::kIndexMcp)] +
             hint.landmarks_px[static_cast<std::size_t>(
                 HandLandmarkIndex::kPinkyMcp)]) /
            3.0;
        const Eigen::Vector2d centre = palm + offset;
        return detector->detect_in_region(pixels, image.width, image.height,
                                          image.stride, centre, kRetryCropPx,
                                          out, nullptr);
    };
    if (left_candidates->empty() && !right_candidates->empty()) {
        (void)retry(left_.get(), image.left.data(), right_candidates->front(),
                    -kRightEyeOffset, left_candidates);
    } else if (right_candidates->empty() && !left_candidates->empty()) {
        (void)retry(right_.get(), image.right.data(), left_candidates->front(),
                    kRightEyeOffset, right_candidates);
    }
    return true;
}

}  // namespace hand_pointer
