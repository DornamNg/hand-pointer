#include "hand_pointer/gesture_classifier.h"

#include <algorithm>
#include <cmath>

namespace hand_pointer {

namespace {

/// A finger counts as extended when its middle joint is nearly straight.
///
/// The angle at the PIP joint between (PIP - MCP) and (TIP - PIP) is the
/// standard landmark heuristic: an open finger is close to 0 degrees, a fist
/// bends it past 90. The earlier rule compared tip and PIP distances from the
/// wrist instead, and on c3fix.hvrds a held open palm read 0.99-1.40 for the
/// ring finger across frames -- below the 1.25 ratio on a third of them --
/// because a splayed finger points sideways rather than away from the wrist.
/// The bend angle does not depend on how the hand is turned or how wide the
/// fingers are spread.
constexpr double kExtendedBendDeg = 45.0;

/// Fallback thumb-extension test, measured at its IP joint along MCP -> IP ->
/// TIP. Only used when the palm landmarks that give the reach are missing.
constexpr double kThumbExtendedBendDeg = 45.0;

/// A thumb counts as extended when it reaches away from the fingers:
/// |thumb tip - index MCP| / |index MCP - wrist| >= 0.70.
///
/// The IP bend alone cannot tell a thumb tucked over the fingers from a
/// thumbs-up: on live captures a held fist read 35-45 deg at the IP (right on
/// the 45 deg line) and flipped to Thumb_Up every few frames, while a held
/// thumbs-up read up to 57 deg and flipped the other way. Reach separates them
/// cleanly -- 0.12-0.61 for a tucked thumb vs 0.80-1.29 for thumbs-up and
/// thumb-down across two rounds each -- and matches the geometry: a tucked
/// thumb rests against the fingers, an extended one sticks out. Rule B
/// (reach only) scored 97.8% on the seven held gestures of the capture where
/// the IP-bend rule scored 66.6%.
constexpr double kThumbMinSpread = 0.70;

bool measured(const HandObservation& observation, std::size_t index,
              Eigen::Vector3d* out) {
    if (!observation.landmark_measured[index]) {
        return false;
    }
    *out = observation.landmarks_m[index].position_m;
    return true;
}

/// Bend angle in degrees at joint `middle` of the chain a -> middle -> b.
/// Returns false when any joint is missing or the segments are degenerate.
bool bend_degrees(const HandObservation& observation, std::size_t a,
                  std::size_t middle, std::size_t b, double* out_deg) {
    Eigen::Vector3d pa, pm, pb;
    if (!measured(observation, a, &pa) ||
        !measured(observation, middle, &pm) ||
        !measured(observation, b, &pb)) {
        return false;
    }
    const Eigen::Vector3d incoming = pm - pa;
    const Eigen::Vector3d outgoing = pb - pm;
    const double lengths = incoming.norm() * outgoing.norm();
    if (lengths <= 1e-12) {
        return false;
    }
    double cosine = incoming.dot(outgoing) / lengths;
    cosine = cosine > 1.0 ? 1.0 : (cosine < -1.0 ? -1.0 : cosine);
    *out_deg = std::acos(cosine) * 180.0 / 3.14159265358979323846;
    return true;
}

}  // namespace

const char* gesture_name(HandGesture gesture) {
    switch (gesture) {
        case HandGesture::kClosedFist:
            return "Closed_Fist";
        case HandGesture::kOpenPalm:
            return "Open_Palm";
        case HandGesture::kPointingUp:
            return "Pointing_Up";
        case HandGesture::kThumbDown:
            return "Thumb_Down";
        case HandGesture::kThumbUp:
            return "Thumb_Up";
        case HandGesture::kVictory:
            return "Victory";
        case HandGesture::kILoveYou:
            return "ILoveYou";
        case HandGesture::kNone:
        default:
            return "None";
    }
}

GestureResult classify_gesture(const HandObservation& observation) {
    GestureResult result;
    if (!observation.found) {
        return result;
    }

    // Thumb chain: MCP(2) -> IP(3) -> TIP(4).
    double bend = 0.0;
    const bool have_thumb_bend = bend_degrees(observation, 2, 3, 4, &bend);
    if (have_thumb_bend) {
        result.bend_deg[0] = bend;
    }
    // Thumb MCP bend (CMC 1 -> MCP 2 -> IP 3), reach and axis alignment: logged
    // by the probe so the Thumb_Up / Closed_Fist boundary can be checked on
    // real data. Reach is also part of the thumb-extended rule below.
    double thumb_mcp_bend = 0.0;
    if (bend_degrees(observation, 1, 2, 3, &thumb_mcp_bend)) {
        result.thumb_mcp_bend_deg = thumb_mcp_bend;
    }
    Eigen::Vector3d wrist, index_mcp, thumb_tip;
    const bool have_wrist = measured(observation, 0, &wrist);
    const bool have_index_mcp = measured(observation, 5, &index_mcp);
    const bool have_thumb_tip = measured(observation, 4, &thumb_tip);
    if (have_wrist && have_index_mcp && have_thumb_tip) {
        const double palm = (index_mcp - wrist).norm();
        if (palm > 1e-6) {
            result.thumb_spread = (thumb_tip - index_mcp).norm() / palm;
        }
    }
    Eigen::Vector3d thumb_mcp, middle_mcp;
    if (have_wrist && measured(observation, 9, &middle_mcp) &&
        measured(observation, 2, &thumb_mcp) && have_thumb_tip) {
        const Eigen::Vector3d axis = middle_mcp - wrist;
        const Eigen::Vector3d thumb_dir = thumb_tip - thumb_mcp;
        const double lengths = axis.norm() * thumb_dir.norm();
        if (lengths > 1e-12) {
            result.thumb_axis_alignment =
                std::clamp(axis.dot(thumb_dir) / lengths, -1.0, 1.0);
        }
    }
    if (result.thumb_spread >= 0.0) {
        // A measured reach decides on its own; the IP bend of a real thumb
        // wanders across 45 deg in both poses, the reach does not.
        result.fingers.thumb = result.thumb_spread >= kThumbMinSpread;
    } else if (have_thumb_bend) {
        // No palm landmarks: the IP bend alone is the honest fallback.
        result.fingers.thumb = bend < kThumbExtendedBendDeg;
    }
    // Finger chains: MCP -> PIP -> TIP.
    const std::size_t finger_joints[4][3] = {
        {5, 6, 8}, {9, 10, 12}, {13, 14, 16}, {17, 18, 20}};
    bool* const finger_flags[4] = {&result.fingers.index,
                                   &result.fingers.middle,
                                   &result.fingers.ring,
                                   &result.fingers.pinky};
    for (int i = 0; i < 4; ++i) {
        if (bend_degrees(observation, finger_joints[i][0],
                         finger_joints[i][1], finger_joints[i][2], &bend)) {
            result.bend_deg[i + 1] = bend;
            *finger_flags[i] = bend < kExtendedBendDeg;
        }
    }

    const FingerState& f = result.fingers;
    const int extended_fingers = static_cast<int>(f.index) +
                                 static_cast<int>(f.middle) +
                                 static_cast<int>(f.ring) +
                                 static_cast<int>(f.pinky);

    // Order matters: the specific shapes are checked before the two broad ones.
    if (f.thumb && f.index && f.pinky && !f.middle && !f.ring) {
        result.gesture = HandGesture::kILoveYou;
    } else if (f.index && f.middle && !f.ring && !f.pinky) {
        result.gesture = HandGesture::kVictory;
    } else if (f.index && !f.middle && !f.ring && !f.pinky) {
        result.gesture = HandGesture::kPointingUp;
    } else if (extended_fingers == 4) {
        result.gesture = HandGesture::kOpenPalm;
    } else if (extended_fingers == 0) {
        if (!f.thumb) {
            result.gesture = HandGesture::kClosedFist;
        } else {
            // Thumb up or down is decided by the image direction of the thumb:
            // the vendor frame has y pointing DOWN, so "up" is a negative y.
            Eigen::Vector3d wrist, thumb_tip;
            if (measured(observation, 0, &wrist) &&
                measured(observation, 4, &thumb_tip)) {
                result.gesture = (thumb_tip.y() < wrist.y())
                                     ? HandGesture::kThumbUp
                                     : HandGesture::kThumbDown;
            }
        }
    }
    return result;
}

}  // namespace hand_pointer
