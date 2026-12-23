#include "hand_pointer/pinch_state_machine.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace hand_pointer {

namespace {
/// Below this a "palm length" is a degenerate landmark set, not a hand: a ratio
/// against it would put the threshold anywhere. 30 mm is well under the
/// smallest adult palm (about 80 mm) and well over the noise.
constexpr double kMinPalmLengthMm = 30.0;
}  // namespace

const char* pinch_reason_text(PinchReason reason) {
    switch (reason) {
        case PinchReason::kNoHand:
            return "no hand";
        case PinchReason::kBadRayGap:
            return "bad ray gap";
        case PinchReason::kCoasting:
            return "coasting";
        case PinchReason::kFillingWindow:
            return "filling window";
        case PinchReason::kNotArmed:
            return "not armed";
        case PinchReason::kBetweenThresholds:
            return "between thresholds";
        case PinchReason::kIndexFolded:
            return "index folded";
        case PinchReason::kRefractory:
            return "refractory";
        case PinchReason::kOpen:
            return "open";
        case PinchReason::kHolding:
            return "holding";
        case PinchReason::kReleasePending:
            return "release pending";
        case PinchReason::kPressed:
            return "pressed";
        case PinchReason::kReleased:
            return "released";
    }
    return "unknown";
}

PinchStateMachine::PinchStateMachine(PinchConfig config) : config_(config) {
    config_.median_window =
        std::clamp(config_.median_window, 1, kMaxMedianWindow);
    config_.refractory_frames = std::max(config_.refractory_frames, 0);
    config_.min_missing_frames = std::max(config_.min_missing_frames, 0);
    config_.max_missing_ms = std::max(config_.max_missing_ms, 0.0);
    config_.release_confirm_frames =
        std::max(config_.release_confirm_frames, 1);
}

PinchStateMachine::Gate PinchStateMachine::gate_for(
    const HandObservation& observation) const {
    Gate gate;
    gate.enter_mm = config_.enter_mm;
    gate.release_mm = config_.release_mm;
    if (!config_.use_ratio_gate) {
        return gate;
    }
    const double palm_mm = observation.quality.palm_length_m * 1000.0;
    if (!std::isfinite(palm_mm) || palm_mm < kMinPalmLengthMm) {
        // No usable palm: the absolute gate is the honest fallback. It carries
        // the 8.8% capture-to-capture bias, which is still far better than
        // dividing by a degenerate landmark set.
        return gate;
    }
    gate.ratio_active = true;
    if (config_.use_dual_ratio_gate) {
        // Image-plane gate is the primary one; the 3D gate is a looser upper
        // bound that rejects depth-inconsistent frames (occlusion, overlapping
        // hands) which shrink the projected gap without a real pinch.
        gate.enter_mm = config_.enter_ratio_3d * palm_mm;
        gate.release_mm = config_.release_ratio_3d * palm_mm;
        gate.enter_image_mm = config_.enter_ratio * palm_mm;
        gate.release_image_mm = config_.release_ratio * palm_mm;
        gate.image_gate_active = true;
        return gate;
    }
    // Pre-2026-12-23 single 3D ratio gate.
    gate.enter_mm = config_.enter_ratio * palm_mm;
    gate.release_mm = config_.release_ratio * palm_mm;
    return gate;
}

PinchEvent PinchStateMachine::update(const HandObservation& observation) {
    PinchEvent event;
    if (!observation.found) {
        return on_missing(PinchReason::kNoHand, observation.timestamp_ns);
    }

    // Two rays that miss each other by more than the gate describe two different
    // points in space. Hold everything: no sample into the window, no threshold
    // crossing. The gate rejects, it does not repair -- and it does not clear
    // the state either, because "the stereo is briefly bad" is not "the hand
    // opened".
    //
    // This frame is neither evidence the hand is there nor evidence it is gone,
    // so it also leaves the missing counter alone: it does not extend a dropout
    // and it does not end one.
    if (observation.quality.rays_measured &&
        observation.quality.index_ray_gap_m * 1000.0 > config_.max_ray_gap_mm) {
        event.reason = PinchReason::kBadRayGap;
        return event;
    }

    const Eigen::Vector3d gap_vector =
        observation.index_tip.position_m - observation.thumb_tip.position_m;
    const double gap_mm = gap_vector.norm() * 1000.0;
    // The optical axis is z: the image-plane component is x/y only.
    const double image_gap_mm =
        std::hypot(gap_vector.x(), gap_vector.y()) * 1000.0;
    if (!std::isfinite(gap_mm) || !std::isfinite(image_gap_mm)) {
        // found == true with unusable coordinates is a dropout wearing a
        // different hat: nothing downstream can use this frame.
        return on_missing(PinchReason::kBadRayGap, observation.timestamp_ns);
    }
    missing_frames_ = 0;
    missing_ms_ = 0.0;
    hole_start_ns_ = 0;
    push_gap(gap_mm, image_gap_mm);
    ++frame_;
    const double gap = median_gap();
    const double image_gap = median_image_gap();
    const Gate gate = gate_for(observation);
    const bool past_release =
        gap > gate.release_mm ||
        (gate.image_gate_active && image_gap > gate.release_image_mm);
    const bool below_enter =
        gap < gate.enter_mm &&
        (!gate.image_gate_active || image_gap < gate.enter_image_mm);

    if (state_ == PinchState::kPinched) {
        if (past_release) {
            ++open_frames_;
            if (open_frames_ >= config_.release_confirm_frames) {
                state_ = PinchState::kOpen;
                armed_ = true;
                event.released = true;
                event.reason = PinchReason::kReleased;
            } else {
                // One frame past the threshold is how MediaPipe reports a pinch
                // that is still held: the fingertips overlap and the two
                // landmarks snap apart for a frame. Requiring the next frame to
                // agree costs a frame and saves the press.
                event.reason = PinchReason::kReleasePending;
            }
        } else {
            open_frames_ = 0;
            event.reason = PinchReason::kHolding;
        }
        return event;
    }
    open_frames_ = 0;

    if (past_release) {
        armed_ = true;
        event.reason = PinchReason::kOpen;
        return event;
    }
    if (!armed_) {
        // A latch, not a debounce. Without it a slow close reports one press per
        // frame while the fingers keep approaching.
        event.reason = PinchReason::kNotArmed;
        return event;
    }
    if (gap_count_ < config_.median_window) {
        // Right after a dropout the window is one or two samples deep, and a
        // median that shallow is as noisy as the raw measurement it replaced.
        event.reason = PinchReason::kFillingWindow;
        return event;
    }
    if (!below_enter) {
        event.reason = PinchReason::kBetweenThresholds;
        return event;
    }
    const double extension = index_extension(observation);
    if (extension > 0.0 && extension <= config_.min_index_extension) {
        // A fist has a small thumb-index gap too, so require the index to be out.
        event.reason = PinchReason::kIndexFolded;
        return event;
    }
    if (has_pressed_ &&
        frame_ - last_press_frame_ < config_.refractory_frames) {
        event.reason = PinchReason::kRefractory;
        return event;
    }

    state_ = PinchState::kPinched;
    armed_ = false;
    has_pressed_ = true;
    last_press_frame_ = frame_;
    event.pressed = true;
    event.reason = PinchReason::kPressed;
    return event;
}

void PinchStateMachine::reset() {
    state_ = PinchState::kOpen;
    armed_ = false;
    has_pressed_ = false;
    gap_count_ = 0;
    missing_frames_ = 0;
    missing_ms_ = 0.0;
    hole_start_ns_ = 0;
    open_frames_ = 0;
    frame_ = 0;
    last_press_frame_ = 0;
}

PinchState PinchStateMachine::state() const { return state_; }

double PinchStateMachine::median_gap_mm() const {
    return gap_count_ > 0 ? median_gap() : -1.0;
}

double PinchStateMachine::median_image_gap_mm() const {
    return gap_count_ > 0 ? median_image_gap() : -1.0;
}

void PinchStateMachine::push_gap(double gap_mm, double image_gap_mm) {
    const int window = config_.median_window;
    if (gap_count_ < window) {
        gaps_[gap_count_] = gap_mm;
        image_gaps_[gap_count_] = image_gap_mm;
        ++gap_count_;
        return;
    }
    // Keep the windows in chronological order; at most 9 doubles, so the shift
    // is cheaper than the index arithmetic a ring buffer would need.
    std::move(gaps_.begin() + 1, gaps_.begin() + window, gaps_.begin());
    gaps_[window - 1] = gap_mm;
    std::move(image_gaps_.begin() + 1, image_gaps_.begin() + window,
              image_gaps_.begin());
    image_gaps_[window - 1] = image_gap_mm;
}

double PinchStateMachine::median_of(
    const std::array<double, kMaxMedianWindow>& window) const {
    std::array<double, kMaxMedianWindow> sorted{};
    std::copy_n(window.begin(), gap_count_, sorted.begin());
    const int middle = gap_count_ / 2;
    std::nth_element(sorted.begin(), sorted.begin() + middle,
                     sorted.begin() + gap_count_);
    return sorted[static_cast<std::size_t>(middle)];
}

double PinchStateMachine::median_gap() const { return median_of(gaps_); }

double PinchStateMachine::median_image_gap() const {
    return median_of(image_gaps_);
}

double PinchStateMachine::index_extension(
    const HandObservation& observation) {
    if (!observation.quality.palm_measured ||
        observation.quality.palm_width_m <= 0.0) {
        return 0.0;  // unknown, so the gate is skipped rather than guessed
    }
    return (observation.index_tip.position_m - observation.wrist.position_m)
               .norm() /
           observation.quality.palm_width_m;
}

/// A frame with no usable observation.
///
/// Short holes are coasted through: state, latch and median window are all left
/// exactly as they were, and nothing is emitted. The window survives on purpose
/// -- it takes one sample per frame, so after the hole the median is at most two
/// samples stale (with a window of five, the third fresh sample takes it over).
/// Emptying it instead would re-cost median_window frames on the way back, which
/// at 1.67 Hz is the same lost click the coasting is meant to prevent.
///
/// Long holes are a different thing: the hand may genuinely be gone, so the
/// press ends and the latch clears, exactly as before. "Long" is measured in
/// milliseconds from the first missing frame -- see PinchConfig.
///
/// frame_ advances here even though no sample does. It is the pipeline's clock,
/// not a sample counter -- the refractory window is measured in frames and must
/// not be frozen for the duration of a hole.
PinchEvent PinchStateMachine::on_missing(PinchReason reason,
                                        std::int64_t timestamp_ns) {
    PinchEvent event;
    ++frame_;
    if (missing_frames_ == 0) {
        hole_start_ns_ = timestamp_ns;
        missing_ms_ = 0.0;
    }
    ++missing_frames_;
    // A hole whose frames all carry the same timestamp (a replay without device
    // times) reads as zero milliseconds, so only min_missing_frames applies.
    // Advancing the clock is the caller's job, and both the probe and the live
    // path hand over a real device timestamp.
    if (hole_start_ns_ > 0 && timestamp_ns > hole_start_ns_) {
        missing_ms_ = static_cast<double>(timestamp_ns - hole_start_ns_) / 1e6;
    }
    if (missing_frames_ <= config_.min_missing_frames ||
        missing_ms_ < config_.max_missing_ms) {
        event.reason = PinchReason::kCoasting;
        return event;
    }
    force_release(&event, reason);
    return event;
}

void PinchStateMachine::force_release(PinchEvent* event,
                                      PinchReason reason) {
    const bool was_pinched = state_ == PinchState::kPinched;
    state_ = PinchState::kOpen;
    armed_ = false;
    open_frames_ = 0;
    // Stale geometry must not decide the next press: after the hand comes back
    // the median has to be rebuilt from frames that belong to the new hand.
    gap_count_ = 0;
    // missing_frames_ is deliberately left alone: the hole that got us here is
    // still going, so every further frame in it must report the same reason
    // instead of restarting the coast from zero.
    if (event != nullptr) {
        event->released = was_pinched;
        event->reason = reason;
    }
}

}  // namespace hand_pointer
