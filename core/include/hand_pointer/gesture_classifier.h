#pragma once

#include "hand_pointer/hand_observation.h"

namespace hand_pointer {

/// The seven canned gestures MediaPipe's GestureRecognizer ships with, plus
/// `kNone` for "not one of them".
///
/// Classified here from the 21 triangulated landmarks instead of running the
/// GestureRecognizer model: the landmarks are already computed, so the rules
/// cost microseconds and no second network. The names match MediaPipe's so a
/// later swap to the model does not rename anything.
enum class HandGesture {
    kNone,
    kClosedFist,
    kOpenPalm,
    kPointingUp,
    kThumbDown,
    kThumbUp,
    kVictory,
    kILoveYou,
};

const char* gesture_name(HandGesture gesture);

/// Which fingers the rules consider extended. Exposed for tests and for a
/// caller that wants the per-finger state without picking a gesture.
struct FingerState {
    bool thumb = false;
    bool index = false;
    bool middle = false;
    bool ring = false;
    bool pinky = false;
};

struct GestureResult {
    HandGesture gesture = HandGesture::kNone;
    FingerState fingers;
    /// Bend angle in degrees at the middle joint of each finger, in
    /// thumb/index/middle/ring/pinky order: 0 is a straight finger, 180 is
    /// folded back onto itself. Negative when the landmarks needed for that
    /// finger were not measured. Exposed so a tuning pass can see how far a
    /// frame sits from the threshold instead of only which side it landed on.
    double bend_deg[5] = {-1.0, -1.0, -1.0, -1.0, -1.0};
    /// Bend angle in degrees at the thumb MCP joint (CMC 1 -> MCP 2 -> IP 3).
    /// Negative when not measured. The IP bend alone does not separate a
    /// tucked thumb from a thumbs-up -- both hover around the 45 deg line on
    /// live data -- while a tucked thumb folds at the MCP and an extended
    /// thumbs-up does not.
    double thumb_mcp_bend_deg = -1.0;
    /// |thumb tip - index MCP| / |index MCP - wrist|: how far the thumb reaches
    /// away from the fingers, in palm lengths. A tucked thumb rests against
    /// the fingers (0.12-0.61 on live data); a thumbs-up sticks out (0.80+).
    /// This is the thumb-extended test when measured: < 0.70 counts as tucked,
    /// so a straight but folded thumb stays a Closed_Fist. Negative when the
    /// palm landmarks were not measured (then the IP bend decides instead).
    double thumb_spread = -1.0;
    /// Cosine of the angle between the thumb direction (MCP 2 -> tip 4) and
    /// the palm axis (wrist 0 -> middle MCP 9): +1 is a thumb pointing the way
    /// the fingers point (a thumbs-up), around 0 or negative is a thumb folded
    /// across or tucked against the fingers. -2 when not measured.
    double thumb_axis_alignment = -2.0;
};

/// Classify one frame. Returns `kNone` when the hand is not found or the
/// landmarks the rules need were not measured (occluded, low presence).
GestureResult classify_gesture(const HandObservation& observation);

}  // namespace hand_pointer
