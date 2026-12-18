#pragma once

#include <array>
#include <cstdint>

#include "hand_pointer/gesture_classifier.h"

namespace hand_pointer {

/// Why an update produced the confirmed gesture it did. Diagnostic only --
/// nothing downstream branches on it -- but a gesture that never switches
/// cannot be debugged without it.
enum class GestureReason {
    /// The vote window is still filling; the confirmed gesture is held.
    kFillingWindow,
    /// The confirmed gesture did not change: it still holds the majority, or
    /// no candidate reached the confirmation count yet.
    kHolding,
    /// Another gesture reached the confirmation count and became confirmed.
    kSwitching,
    /// No observation this frame, but the hole is short enough to coast.
    kCoasting,
    /// The hole outlasted max_missing_ms: the confirmed gesture was dropped.
    kLost,
};

const char* gesture_reason_text(GestureReason reason);

/// Temporal smoothing for the rule-based classifier.
///
/// `classify_gesture` reads joint angles from one frame. On moving hands the
/// bend angles sit right at the 45 deg threshold (live3c showed fingers at
/// 40-60 deg jumping between Victory / Pointing_Up / ILoveYou / None within
/// one held pose), so a single frame is not an interaction signal. This keeps
/// a sliding window of raw classifications and only changes the confirmed
/// gesture when a candidate holds a majority of that window -- the same
/// confirm-frames idea as PinchStateMachine, applied to a 7-way label instead
/// of a binary state.
struct GestureStabilizerConfig {
    /// Frames in the sliding vote window.
    int window_frames = 5;
    /// Frames in the window that must agree before the confirmed gesture
    /// changes. Clamped to (window_frames / 2, window_frames]: a confirmation
    /// count at or below half the window would let two gestures both pass on
    /// the same window (a tie), which is exactly the flicker this exists to
    /// remove.
    int confirm_frames = 3;
    /// Consecutive frames the candidate must own at the end of the window.
    ///
    /// A majority alone lets a strict A/B/A/B/A alternation unseat the
    /// confirmed gesture every frame once the window saturates (the last five
    /// frames are always three of whichever gesture just arrived). Demanding
    /// that the candidate is also the most recent frames stops that without
    /// adding latency to a clean switch: confirm_frames in a row satisfies
    /// both conditions on the same frame. 1 disables the trailing check.
    int min_run_frames = 2;
    /// A hole in the observations up to this long is coasted through: the
    /// confirmed gesture is held and the vote window survives, because a
    /// dropped frame is not the user changing gesture. 450 ms is the same
    /// tolerance PinchConfig uses (three reference projects converged on it).
    double max_missing_ms = 450.0;
    /// Floor for the above: this many consecutive missing frames are always
    /// coasted, however long they take (same reasoning as
    /// PinchConfig::min_missing_frames -- frame intervals vary).
    int min_missing_frames = 1;
};

struct GestureDecision {
    /// The stabilised gesture. This is what interaction code should read.
    HandGesture gesture = HandGesture::kNone;
    /// This frame's raw classification (kNone on a missing frame).
    HandGesture raw = HandGesture::kNone;
    /// True on the one update where `gesture` changed.
    bool changed = false;
    /// True when the frame had no observation and the previous confirmed
    /// gesture is being held through the hole.
    bool coasting = false;
    /// Votes for `gesture` in the current window.
    int votes = 0;
    GestureReason reason = GestureReason::kFillingWindow;
};

class GestureStabilizer {
public:
    static constexpr int kMaxWindowFrames = 15;

    explicit GestureStabilizer(GestureStabilizerConfig config = {});

    /// Feed one accepted frame's classification.
    GestureDecision update(const GestureResult& result,
                           std::int64_t timestamp_ns);
    /// Feed a frame with no observation (pairing failed / no hand).
    GestureDecision update_missing(std::int64_t timestamp_ns);
    void reset();

    HandGesture confirmed() const { return confirmed_; }
    /// Valid entries currently in the vote window.
    int window_size() const { return count_; }
    int missing_frames() const { return missing_frames_; }
    double missing_ms() const { return missing_ms_; }

private:
    int count_votes(HandGesture gesture) const;
    void clear_window();
    GestureDecision finish(HandGesture raw, bool missing,
                           std::int64_t timestamp_ns);

    GestureStabilizerConfig config_;
    std::array<HandGesture, kMaxWindowFrames> window_{};
    int head_ = 0;   // next slot to write
    int count_ = 0;  // valid entries
    HandGesture confirmed_ = HandGesture::kNone;
    /// Trailing run of identical raw frames (broken by a missing frame).
    HandGesture last_raw_ = HandGesture::kNone;
    int run_ = 0;
    int missing_frames_ = 0;
    double missing_ms_ = 0.0;
    bool in_hole_ = false;
    std::int64_t hole_start_ns_ = 0;
};

}  // namespace hand_pointer
