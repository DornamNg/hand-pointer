#pragma once

#include <array>
#include <cstdint>

#include "hand_pointer/hand_observation.h"

namespace hand_pointer {

enum class PinchState {
    kOpen,
    kPinched,
};

/// Why an update produced the event it did. Diagnostic only -- nothing
/// downstream branches on it -- but a pinch that silently never fires cannot be
/// debugged without it.
enum class PinchReason {
    kNoHand,
    kBadRayGap,
    /// Frames are missing but not enough of them yet to give up the press.
    kCoasting,
    kFillingWindow,
    kNotArmed,
    kBetweenThresholds,
    kIndexFolded,
    kRefractory,
    kOpen,
    kHolding,
    /// Past release_mm, but not for long enough to count as open yet.
    kReleasePending,
    kPressed,
    kReleased,
};

const char* pinch_reason_text(PinchReason reason);

/// Thresholds in millimetres of 3D thumb-to-index distance.
///
/// The previous version compared a 2D ratio (enter 0.20 / release 0.30) against
/// the hand's own size. That is scale invariant, which sounds right and is not:
/// the same finger gap maps to a different ratio at 25 cm and at 60 cm, so a
/// threshold tuned close up fires late far away. Once stereo supplies depth the
/// quantity the user perceives is available directly.
///
/// The median window is a frame count because a window is inherently one frame
/// per sample. The tolerances below are not: they describe how long a user is
/// allowed to be unobserved, which is a duration.
struct PinchConfig {
    /// Gate the pinch on `gap / palm_length` instead of absolute millimetres.
    ///
    /// The detector's palm length carries a per-capture bias of 8.8%: the same
    /// hand measured 94.32 mm on hand7 and 86.11 mm on hand8, while within a
    /// capture the scatter is only 2.3-4.5% (runbook 9.23). A fixed millimetre
    /// gate therefore describes a different physical gap on different captures
    /// -- about 4 mm at the 45 mm point, 9% of the gate -- whereas dividing by
    /// the palm length in the same frame cancels the bias.
    ///
    /// Absolute millimetres remain as the fallback when the palm length is
    /// unusable, and as the A/B arm.
    bool use_ratio_gate = true;
    /// 0.48 x a 94 mm palm is the old 45 mm gate on hand7's scale; 0.58 x palm
    /// is the old 55 mm release. The 21% hysteresis is the same as 45/55.
    ///
    /// With the dual-ratio gate (the default, see `use_dual_ratio_gate`) these
    /// two numbers gate the *image-plane* gap: the length of only the x/y
    /// component of (index_tip - thumb_tip). Depth noise cannot inflate it.
    ///
    /// The Gate 1 numbers 0.48/0.58 were measured on Mercury's wrist-to-middle-
    /// MCP palm length; `palm_length_m` here is wrist-to-index-MCP, 3.4% longer
    /// on the suite, so the ratios are rescaled (0.48/1.034 = 0.464).
    double enter_ratio = 0.465;
    double release_ratio = 0.565;
    /// Dual-ratio pinch gate (Gate 1 tuning, docs/l3-gate1-tune.md).
    ///
    /// The 3D thumb-index gap is inflated by thumb/index depth disagreement
    /// (|dz|): on clip 02 at 52 cm the image-plane gap of a real pinch was
    /// 28.7 mm (same as MediaPipe's 27.9 mm) while the 3D gap was 63.6 mm
    /// because dz was 57 mm. A single 3D ratio gate therefore missed 2 of 3
    /// pinches at distance and 1 of 3 at low light. Requiring BOTH
    ///   image-plane gap / palm < enter_ratio       (0.465)
    ///   3D gap / palm         < enter_ratio_3d     (0.56, loose upper bound)
    /// (both rescaled from 0.48/0.58 for the wrist-to-index-MCP palm; feasible
    /// ranges on the 12 clips are 0.446-0.491 and 0.546-0.569).
    /// recovers group A 12/12 pinches while keeping 0 false presses on the
    /// occlusion/two-hand/motion clips: when occlusion or overlapping palms
    /// shrink the image-plane gap but the depth mismatch stays large, the 3D
    /// gate blocks the press (clip 11: r2 0.45 but r3 0.61).
    ///
    /// Release is the OR of the two release ratios (either gap opening is
    /// enough). Set `use_dual_ratio_gate = false` for the pre-2026-12-23
    /// single 3D ratio gate (enter_ratio/release_ratio against the 3D gap).
    bool use_dual_ratio_gate = true;
    double enter_ratio_3d = 0.56;
    double release_ratio_3d = 0.66;
    double enter_mm = 45.0;
    double release_mm = 55.0;
    /// Samples in the gap median window.
    ///
    /// Five was the replay baseline and cost two frames of latency on the press
    /// and three on the release (measured on hand7: raw crosses at i=34, event
    /// at i=37). Three halves that, and on 412 replayed frames across hand7 and
    /// hand8 it produced exactly the same events -- including hand8's four
    /// dips in eleven frames at i=176..186, which no window reported twice.
    /// One is not offered as a default: a press has no confirmation stage, so a
    /// single noisy frame would fire it, while a release still has
    /// release_confirm_frames behind it. The tolerance is symmetric only at 3+.
    int median_window = 3;
    int refractory_frames = 6;
    double min_index_extension = 1.9;
    double max_ray_gap_mm = 15.0;
    /// How long a hole in the observations may last before the press is given
    /// up, in milliseconds.
    ///
    /// A dropped frame is not an open hand. force_release() also clears the
    /// latch, so a hand that stays closed at 30 mm never re-arms (re-arming
    /// needs a gap past release_mm) and every click after the dropout is lost.
    ///
    /// 450 ms is the value three independent projects converged on (HyperXR's
    /// "only past 450 ms counts as lost"; Pocket XR's lostAfterMs = 450, with
    /// lockLostMs = 250 for the press). It has to be a duration rather than a
    /// frame count: a frame is 600 ms at today's 1.67 Hz and 50 ms once the
    /// delegate lands, so "3 frames" means 1.8 s now and 150 ms later.
    double max_missing_ms = 450.0;
    /// Floor for the above: this many consecutive missing frames are always
    /// coasted through, however long they take.
    ///
    /// Without it a 600 ms frame interval would make max_missing_ms unreachable
    /// -- the second frame of a hole would already be past it -- and every
    /// single dropped frame would cost the press again. 0 restores the old
    /// "one dropped frame releases" behaviour for an A/B on the same replay.
    int min_missing_frames = 1;
    /// How many consecutive frames must read past release_mm before a pinch
    /// ends. Pocket XR shipped this at 1 in 0.5.0 and moved it to 2 in 0.5.4:
    /// "a single bad frame (MediaPipe's fingers snapping apart for 33 ms) ended
    /// a press or a drag". The other two reference projects agree.
    int release_confirm_frames = 2;
};

struct PinchEvent {
    bool pressed = false;
    bool released = false;
    PinchReason reason = PinchReason::kOpen;
};

class PinchStateMachine {
public:
    static constexpr int kMaxMedianWindow = 9;

    explicit PinchStateMachine(PinchConfig config = {});

    PinchEvent update(const HandObservation& observation);
    void reset();
    PinchState state() const;
    /// Median of the 3D gap window, or a negative value while the window is
    /// empty.
    double median_gap_mm() const;
    /// Median of the image-plane (x,y) gap window, or a negative value while
    /// the window is empty.
    double median_image_gap_mm() const;
    /// How many frames in a row have arrived without a usable observation.
    /// Reported by diagnostics; nothing downstream branches on it.
    int missing_frames() const { return missing_frames_; }
    /// How long the current hole has lasted, in ms. Zero when no hole is open.
    double missing_ms() const { return missing_ms_; }

private:
    /// This frame's thresholds in millimetres. A ratio gate still compares
    /// millimetres internally -- it only moves where the thresholds sit -- so
    /// the median window keeps its meaning and nothing else has to change.
    struct Gate {
        /// 3D gap thresholds (in the dual gate these come from the relaxed
        /// 3D ratios; in the absolute fallback they are enter_mm/release_mm).
        double enter_mm = 0.0;
        double release_mm = 0.0;
        /// Image-plane gap thresholds; only meaningful when
        /// `image_gate_active` is true.
        double enter_image_mm = 0.0;
        double release_image_mm = 0.0;
        bool ratio_active = false;
        bool image_gate_active = false;
    };

    Gate gate_for(const HandObservation& observation) const;
    PinchEvent on_missing(PinchReason reason, std::int64_t timestamp_ns);
    void force_release(PinchEvent* event, PinchReason reason);
    void push_gap(double gap_mm, double image_gap_mm);
    double median_of(const std::array<double, kMaxMedianWindow>& window) const;
    double median_gap() const;
    double median_image_gap() const;
    static double index_extension(const HandObservation& observation);

    PinchConfig config_;
    PinchState state_ = PinchState::kOpen;
    bool armed_ = false;
    bool has_pressed_ = false;
    std::array<double, kMaxMedianWindow> gaps_{};
    std::array<double, kMaxMedianWindow> image_gaps_{};
    int gap_count_ = 0;
    int missing_frames_ = 0;
    double missing_ms_ = 0.0;
    std::int64_t hole_start_ns_ = 0;
    /// Consecutive frames past release_mm while pinched.
    int open_frames_ = 0;
    std::int64_t frame_ = 0;
    std::int64_t last_press_frame_ = 0;
};

}  // namespace hand_pointer
