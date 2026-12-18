#include <iostream>
#include <string_view>

#include "hand_pointer/gesture_classifier.h"

namespace {

int failures = 0;

void check(bool condition, std::string_view message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        ++failures;
    }
}

// A hand in the vendor frame (x right, y down, z forward), wrist at the
// origin, fingers along +z. `extended` picks per finger whether the tip sits
// past the PIP (open) or folds back towards the wrist (curled).
hand_pointer::HandObservation make_hand(bool index, bool middle, bool ring,
                                        bool pinky, bool thumb,
                                        double thumb_tip_y = -0.05) {
    using Eigen::Vector3d;
    hand_pointer::HandObservation o;
    o.found = true;
    for (std::size_t i = 0; i < hand_pointer::kHandLandmarkCount; ++i) {
        o.landmark_measured[i] = true;
        o.landmarks_m[i].position_m = Vector3d::Zero();
    }
    const auto set = [&o](std::size_t i, double x, double y, double z) {
        o.landmarks_m[i].position_m = Vector3d(x, y, z);
    };
    set(0, 0.0, 0.0, 0.0);  // wrist
    // Index MCP is placed below with the finger table; thumb geometry follows
    // it and only relies on its own chain 2 -> 3 -> 4.

    // Finger joint triples: (mcp, pip, tip). x offset spreads the fingers.
    struct Finger {
        std::size_t mcp, pip, tip;
        double x;
        bool extended;
    };
    const Finger fingers[] = {
        {5, 6, 8, 0.02, index},
        {9, 10, 12, 0.03, middle},
        {13, 14, 16, 0.04, ring},
        {17, 18, 20, 0.05, pinky},
    };
    for (const auto& f : fingers) {
        set(f.mcp, f.x, 0.0, 0.10);
        set(f.pip, f.x, 0.0, 0.13);
        // Extended: tip well past the PIP. Curled: tip folds back near the
        // wrist so its distance to the wrist drops below the PIP's.
        set(f.tip, f.x, 0.0, f.extended ? 0.19 : 0.09);
    }
    // Thumb: MCP at (0.03, 0, 0.06), IP at (0.055, 0, 0.095). Extended, the tip
    // continues straight out along the same direction (bend ~34 deg at the
    // IP even with the y offset that decides up/down); curled, the tip folds
    // back towards the index knuckle (bend ~160 deg).
    set(2, 0.03, 0.0, 0.06);
    set(3, 0.055, 0.0, 0.095);
    if (thumb) {
        set(4, 0.11, thumb_tip_y, 0.15);
    } else {
        set(4, 0.04, 0.0, 0.085);
    }
    return o;
}

void test_open_palm() {
    const auto r = hand_pointer::classify_gesture(
        make_hand(true, true, true, true, true));
    check(r.gesture == hand_pointer::HandGesture::kOpenPalm,
          "all five extended is Open_Palm");
}

void test_closed_fist() {
    const auto r = hand_pointer::classify_gesture(
        make_hand(false, false, false, false, false));
    check(r.gesture == hand_pointer::HandGesture::kClosedFist,
          "nothing extended is Closed_Fist");
}

void test_pointing_up() {
    const auto r = hand_pointer::classify_gesture(
        make_hand(true, false, false, false, false));
    check(r.gesture == hand_pointer::HandGesture::kPointingUp,
          "index alone is Pointing_Up");
}

void test_victory() {
    const auto r = hand_pointer::classify_gesture(
        make_hand(true, true, false, false, false));
    check(r.gesture == hand_pointer::HandGesture::kVictory,
          "index + middle is Victory");
}

void test_i_love_you() {
    const auto r = hand_pointer::classify_gesture(
        make_hand(true, false, false, true, true));
    check(r.gesture == hand_pointer::HandGesture::kILoveYou,
          "thumb + index + pinky is ILoveYou");
}

void test_thumb_up_and_down() {
    const auto up = hand_pointer::classify_gesture(
        make_hand(false, false, false, false, true, -0.05));
    check(up.gesture == hand_pointer::HandGesture::kThumbUp,
          "thumb above the wrist (negative y) is Thumb_Up");
    const auto down = hand_pointer::classify_gesture(
        make_hand(false, false, false, false, true, +0.05));
    check(down.gesture == hand_pointer::HandGesture::kThumbDown,
          "thumb below the wrist is Thumb_Down");
}

void test_tucked_thumb_is_not_thumb_up() {
    // A thumb folded over the fingers can read straight at the IP joint: on
    // live captures a held fist hovered at 35-45 deg, right on the old 45 deg
    // line, and flipped to Thumb_Up every few frames. Reach separates them:
    // this thumb is straight at the IP (bend ~0) but its tip rests near the
    // index MCP (spread ~0.48 < 0.70), so it must stay a Closed_Fist.
    auto o = make_hand(false, false, false, false, true, -0.05);
    o.landmarks_m[4].position_m = Eigen::Vector3d(0.0675, 0.0, 0.1125);
    const auto r = hand_pointer::classify_gesture(o);
    check(!r.fingers.thumb,
          "a straight thumb resting against the fingers is not extended");
    check(r.gesture == hand_pointer::HandGesture::kClosedFist,
          "a fist with a tucked thumb is Closed_Fist, not Thumb_Up");
    check(r.thumb_spread > 0.0 && r.thumb_spread < 0.70,
          "the tucked thumb's spread is reported below the threshold");
}

void test_missing_landmarks_are_none() {
    auto o = make_hand(true, true, true, true, true);
    o.found = false;
    check(hand_pointer::classify_gesture(o).gesture ==
              hand_pointer::HandGesture::kNone,
          "a hand that is not found is None");
}

void test_gesture_names() {
    check(std::string_view(hand_pointer::gesture_name(
              hand_pointer::HandGesture::kVictory)) == "Victory",
          "gesture_name returns the MediaPipe name");
}

}  // namespace

int main() {
    test_open_palm();
    test_closed_fist();
    test_pointing_up();
    test_victory();
    test_i_love_you();
    test_thumb_up_and_down();
    test_tucked_thumb_is_not_thumb_up();
    test_missing_landmarks_are_none();
    test_gesture_names();

    if (failures != 0) {
        std::cerr << failures << " test(s) failed\n";
        return 1;
    }
    std::cout << "gesture classifier tests passed\n";
    return 0;
}
