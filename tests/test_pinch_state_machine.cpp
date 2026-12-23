#include <cstdint>
#include <iostream>
#include <string_view>
#include <vector>

#include "hand_pointer/pinch_state_machine.h"

namespace {

int failures = 0;

void check(bool condition, std::string_view message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        ++failures;
    }
}

/// A hand whose 3D thumb-to-index gap is exactly `gap_mm`.
///
/// The thumb sits further from the camera than the index tip, which is
/// anatomically silly but geometrically irrelevant: the state machine only ever
/// reads |thumb - index|, the index reach, and the palm width.
hand_pointer::HandObservation hand(double gap_mm,
                                   double index_reach_m = 0.18,
                                   double palm_width_m = 0.08,
                                   double ray_gap_m = 0.001,
                                   double palm_length_m = 0.0) {
    hand_pointer::HandObservation value;
    value.found = true;
    value.wrist.position_m = Eigen::Vector3d(0.0, 0.0, 0.30);
    value.index_tip.position_m =
        Eigen::Vector3d(0.0, 0.0, 0.30 - index_reach_m);
    value.thumb_tip.position_m =
        value.index_tip.position_m + Eigen::Vector3d(0.0, 0.0, gap_mm * 1e-3);
    value.quality.rays_measured = true;
    value.quality.index_ray_gap_m = ray_gap_m;
    value.quality.palm_measured = palm_width_m > 0.0;
    value.quality.palm_width_m = palm_width_m;
    // Zero by default so every test written before the ratio gate keeps using
    // the absolute millimetre thresholds: a zero palm is the documented
    // fallback, not an error.
    value.quality.palm_length_m = palm_length_m;
    return value;
}

/// A hand specified by the image-plane (x) and depth (z) thumb-to-index gap.
/// The 3D gap is hypot(image_gap_mm, depth_gap_mm) -- the same decomposition
/// the dual-ratio gate uses.
hand_pointer::HandObservation hand_3d(double image_gap_mm,
                                      double depth_gap_mm,
                                      double palm_length_m) {
    hand_pointer::HandObservation value;
    value.found = true;
    value.wrist.position_m = Eigen::Vector3d(0.0, 0.0, 0.30);
    value.index_tip.position_m = Eigen::Vector3d(0.0, 0.0, 0.12);
    value.thumb_tip.position_m =
        value.index_tip.position_m +
        Eigen::Vector3d(image_gap_mm * 1e-3, 0.0, depth_gap_mm * 1e-3);
    value.quality.rays_measured = true;
    value.quality.index_ray_gap_m = 0.001;
    value.quality.palm_measured = true;
    value.quality.palm_width_m = 0.08;
    value.quality.palm_length_m = palm_length_m;
    return value;
}

/// A machine plus the clock it is fed from.
///
/// The clock is explicit because the tolerances are durations now: a test that
/// forgot to advance it would silently prove nothing about max_missing_ms. The
/// default step is the 15 Hz bright-frame cadence the reference was measured at
/// (hand7's replay: 66.6 ms between frames).
struct Rig {
    explicit Rig(hand_pointer::PinchConfig config = {},
                 std::int64_t frame_ns = 66'666'667)
        : pinch(config), step_ns(frame_ns) {}

    hand_pointer::PinchStateMachine pinch;
    std::int64_t step_ns;
    std::int64_t now_ns = 0;

    hand_pointer::PinchEvent feed(double gap_mm,
                                  double index_reach_m = 0.18,
                                  double palm_width_m = 0.08,
                                  double ray_gap_m = 0.001) {
        auto value = hand(gap_mm, index_reach_m, palm_width_m, ray_gap_m);
        now_ns += step_ns;
        value.timestamp_ns = now_ns;
        return pinch.update(value);
    }

    hand_pointer::PinchEvent feed(hand_pointer::HandObservation value) {
        now_ns += step_ns;
        value.timestamp_ns = now_ns;
        return pinch.update(value);
    }

    std::vector<hand_pointer::PinchEvent> feed(double gap_mm,
                                               int frames,
                                               double ray_gap_m = 0.001) {
        std::vector<hand_pointer::PinchEvent> events;
        for (int frame = 0; frame < frames; ++frame) {
            events.push_back(feed(gap_mm, 0.18, 0.08, ray_gap_m));
        }
        return events;
    }

    /// One frame in which the detector found nothing.
    hand_pointer::PinchEvent drop() {
        hand_pointer::HandObservation missing;
        missing.found = false;
        now_ns += step_ns;
        missing.timestamp_ns = now_ns;
        return pinch.update(missing);
    }

    std::vector<hand_pointer::PinchEvent> drop(int frames) {
        std::vector<hand_pointer::PinchEvent> events;
        for (int frame = 0; frame < frames; ++frame) {
            events.push_back(drop());
        }
        return events;
    }
};

int count_presses(const std::vector<hand_pointer::PinchEvent>& events) {
    int presses = 0;
    for (const auto& event : events) {
        if (event.pressed) {
            ++presses;
        }
    }
    return presses;
}

int count_releases(const std::vector<hand_pointer::PinchEvent>& events) {
    int releases = 0;
    for (const auto& event : events) {
        if (event.released) {
            ++releases;
        }
    }
    return releases;
}

void test_press_needs_two_of_three_below_enter() {
    // Shipped default: median_window = 3, so the median needs two closed
    // samples before it moves off the open value.
    Rig rig;
    const auto open = rig.feed(80.0, 6);
    check(count_presses(open) == 0, "an open hand never presses");
    check(rig.pinch.state() == hand_pointer::PinchState::kOpen,
          "open hand stays open");

    check(!rig.feed(30.0).pressed,
          "one closed frame of three is a minority, not a press");
    const auto pressed = rig.feed(30.0);
    check(pressed.pressed, "two of three below 45 mm presses");
    check(!pressed.released, "a press is not also a release");
    check(pressed.reason == hand_pointer::PinchReason::kPressed,
          "press reports why");
    check(rig.pinch.state() == hand_pointer::PinchState::kPinched,
          "state is latched after the press");
    check(rig.pinch.median_gap_mm() > 29.0 && rig.pinch.median_gap_mm() < 31.0,
          "median gap tracks the closed fingers");
}

void test_the_five_frame_window_still_needs_three_of_five() {
    // The knob is still selectable, and at five it behaves exactly as the old
    // baseline did: two of five is a minority.
    hand_pointer::PinchConfig config;
    config.median_window = 5;
    Rig rig(config);
    rig.feed(80.0, 6);
    check(!rig.feed(30.0).pressed, "one closed frame of five is a blip");
    check(!rig.feed(30.0).pressed, "two closed frames of five are a minority");
    check(rig.feed(30.0).pressed, "the third closed frame of five presses");
}

void test_latch_reports_one_press_per_close() {
    Rig rig;
    rig.feed(80.0, 6);
    check(count_presses(rig.feed(30.0, 3)) == 1, "closing presses once");
    check(count_presses(rig.feed(30.0, 40)) == 0,
          "holding the fingers together never repeats the press");
    check(rig.pinch.state() == hand_pointer::PinchState::kPinched,
          "a held pinch stays pinched");

    // Without the latch a slow close would report one press per frame while the
    // fingers keep approaching; sweep the gap down and count.
    Rig sweep;
    sweep.feed(90.0, 6);
    int presses = 0;
    for (double gap = 90.0; gap >= 10.0; gap -= 1.0) {
        if (sweep.feed(gap).pressed) {
            ++presses;
        }
    }
    check(presses == 1, "a slow close is exactly one press");
}

void test_hysteresis_needs_a_clear_open_before_release() {
    Rig rig;
    rig.feed(80.0, 6);
    rig.feed(30.0, 3);
    check(count_presses({rig.feed(50.0)}) == 0, "50 mm does not release");
    check(count_releases(rig.feed(50.0, 10)) == 0,
          "the 45-55 mm band holds the current state");
    check(rig.pinch.state() == hand_pointer::PinchState::kPinched,
          "still pinched inside the hysteresis band");

    // The median window is five, so a jump from 50 mm to 60 mm needs three
    // frames before the median itself reads open -- and only then does the
    // two-frame confirmation start counting.
    const auto opened = rig.feed(60.0, 8);
    check(count_releases(opened) == 1, "opening past 55 mm releases exactly once");
    check(rig.pinch.state() == hand_pointer::PinchState::kOpen, "release reopens");
}

void test_one_open_frame_does_not_release() {
    hand_pointer::PinchConfig config;
    config.median_window = 1;  // isolate the confirmation from the median lag
    Rig rig(config);
    rig.feed(80.0);
    check(rig.feed(30.0).pressed, "closed hand presses");

    const auto flicker = rig.feed(60.0);
    check(!flicker.released,
          "one frame past release_mm is not an open hand");
    check(flicker.reason == hand_pointer::PinchReason::kReleasePending,
          "the reason says the release is pending, not that it happened");
    check(rig.pinch.state() == hand_pointer::PinchState::kPinched,
          "the press survives the flicker");

    // The streak has to be consecutive: one closed frame in between resets it.
    check(!rig.feed(30.0).released, "back inside the threshold");
    check(!rig.feed(60.0).released, "the streak started over");
    check(rig.feed(60.0).released, "two in a row release");
}

void test_release_arms_again_but_refractory_blocks_fast_reclick() {
    hand_pointer::PinchConfig config;
    config.median_window = 1;   // each frame decides immediately
    config.refractory_frames = 6;
    Rig rig(config);

    check(!rig.feed(80.0).pressed, "80 mm arms");
    check(rig.feed(30.0).pressed, "first close presses");
    check(!rig.feed(80.0).released,
          "a single open frame only starts the confirmation");
    check(rig.feed(80.0).released, "the second open frame releases");

    // Re-close inside the refractory window: allowed to arm, not to press. The
    // press landed on frame 2 and the window is 6 frames, so the first close
    // after the two-frame release (frame 6) is still inside it.
    check(rig.feed(80.0).reason == hand_pointer::PinchReason::kOpen,
          "open again, and armed");
    const auto blocked = rig.feed(30.0);
    check(!blocked.pressed, "a re-click inside the refractory window is swallowed");
    check(blocked.reason == hand_pointer::PinchReason::kRefractory,
          "and the reason says which gate did it");
    check(rig.feed(80.0).reason == hand_pointer::PinchReason::kOpen,
          "still armed while waiting out the refractory window");
    check(rig.feed(30.0).pressed,
          "after the refractory window the same close presses");
}

void test_fist_does_not_press() {
    Rig rig;
    for (int frame = 0; frame < 6; ++frame) {
        rig.feed(80.0);
    }
    // A fist: small gap, but the index is folded back towards the wrist. The
    // first two frames only get the median down to the threshold; the verdict
    // has to be "folded", not "pressed".
    int presses = 0;
    hand_pointer::PinchEvent last;
    for (int frame = 0; frame < 3; ++frame) {
        last = rig.feed(20.0, 0.06, 0.08);
        presses += last.pressed ? 1 : 0;
    }
    check(presses == 0, "a fist is not a pinch");
    check(last.reason == hand_pointer::PinchReason::kIndexFolded,
          "fist is rejected by the extension gate");
}

void test_unknown_palm_skips_the_extension_gate() {
    hand_pointer::PinchConfig config;
    config.median_window = 1;
    Rig rig(config);
    rig.feed(80.0);
    const auto pressed = rig.feed(30.0, 0.06, 0.0);
    check(pressed.pressed,
          "without a triangulated palm the gate is skipped, not guessed");
}

void test_bad_ray_gap_holds_state_and_does_not_feed_the_window() {
    // Pinned to the five-frame window on purpose: this test is about the ray
    // gate, and the "fourth good frame" arithmetic below is a property of that
    // window. The shipped default of three is covered separately.
    hand_pointer::PinchConfig config;
    config.median_window = 5;
    Rig rig(config);
    rig.feed(80.0, 6);
    rig.feed(30.0, 3);
    check(rig.pinch.state() == hand_pointer::PinchState::kPinched, "pinched first");

    std::vector<hand_pointer::PinchEvent> bad;
    for (int frame = 0; frame < 4; ++frame) {
        bad.push_back(rig.feed(80.0, 0.18, 0.08, 0.040));
    }
    check(count_releases(bad) == 0,
          "an open gap on a bad stereo match does not release the button");
    check(bad.back().reason == hand_pointer::PinchReason::kBadRayGap,
          "the reason names the gate");
    check(rig.pinch.state() == hand_pointer::PinchState::kPinched,
          "a bad match holds the state instead of clearing it");
    check(rig.pinch.missing_frames() == 0,
          "a bad match is not a dropout, so it must not extend one");

    // If those four frames had entered the median window the release would have
    // come on the third good frame anyway -- it must not come before it, and it
    // must not have already happened.
    const auto good = rig.feed(80.0, 4);
    int released_at = -1;
    for (std::size_t index = 0; index < good.size(); ++index) {
        if (good[index].released) {
            released_at = static_cast<int>(index);
        }
    }
    check(count_releases(good) == 1 && released_at == 3,
          "release arrives on the fourth good frame, so the bad ones were "
          "skipped (three reach the median, the fourth confirms it)");
}

void test_one_dropped_frame_is_not_an_open_hand() {
    Rig rig;
    rig.feed(80.0, 6);
    rig.feed(30.0, 3);
    check(rig.pinch.state() == hand_pointer::PinchState::kPinched, "pinched first");

    const auto coasted = rig.drop();
    check(!coasted.released, "one dropped frame does not release the button");
    check(coasted.reason == hand_pointer::PinchReason::kCoasting,
          "the reason says it coasted, not that the hand opened");
    check(rig.pinch.state() == hand_pointer::PinchState::kPinched,
          "the latch survives a hole of one frame");
    check(rig.pinch.missing_frames() == 1, "the hole is counted");
    // Emptying the window here would re-cost median_window frames on the way
    // back, which at 1.67 Hz is the same lost click coasting exists to avoid.
    check(rig.pinch.median_gap_mm() > 29.0 && rig.pinch.median_gap_mm() < 31.0,
          "coasting keeps the median window, closed fingers and all");

    const auto resumed = rig.feed(30.0);
    check(resumed.reason == hand_pointer::PinchReason::kHolding,
          "holding resumes once frames come back");
    check(rig.pinch.missing_frames() == 0, "a usable frame ends the hole");
    check(rig.pinch.missing_ms() == 0.0, "and empties its clock");
}

/// The click this is really about: a blink between arming and closing.
///
/// force_release() clears armed_, and re-arming needs a gap past 55 mm. A hand
/// closing from open sits well inside that, so before the fix one dropped frame
/// here cost the press outright -- not delayed, gone.
void test_dropout_while_armed_keeps_the_latch() {
    Rig rig;
    rig.feed(80.0, 6);  // wide open: armed, nothing pressed yet
    rig.drop();         // the frame where the detector blinks
    check(count_presses(rig.feed(30.0, 3)) == 1,
          "a blink before the close does not swallow the press");
}

/// How long a hole may last is a duration, so the frame count that fits inside
/// it has to come from the frame interval, not the other way round.
void test_hole_length_is_measured_in_milliseconds() {
    // 15 Hz: a frame is 66.7 ms, so 450 ms is roughly seven of them. The frame
    // count is what the old constant was; here it is the derived quantity.
    Rig fast;
    fast.feed(80.0, 6);
    fast.feed(30.0, 3);
    const auto coasted = fast.drop(7);
    check(count_releases(coasted) == 0,
          "seven frames at 15 Hz are 400 ms, still inside the tolerance");
    check(coasted.back().reason == hand_pointer::PinchReason::kCoasting,
          "and still reported as coasting");
    check(fast.pinch.missing_ms() < 450.0,
          "the hole is timed, not counted: seven frames read as 400 ms");
    const auto lost = fast.drop();
    check(lost.released, "the eighth frame crosses 450 ms and gives up");

    // 1.67 Hz, the rate the device actually runs at: one frame is already
    // 600 ms, so the same 450 ms buys exactly one frame of tolerance. That is
    // the behaviour 3 frames was standing in for, without the 1.8 s it cost.
    Rig slow({}, 600'000'000);
    slow.feed(80.0, 6);
    slow.feed(30.0, 3);
    check(!slow.drop().released, "the first frame of the hole always coasts");
    const auto second = slow.drop();
    check(second.released,
          "at 1.67 Hz the second missing frame is past 450 ms and gives up");
    check(second.reason == hand_pointer::PinchReason::kNoHand,
          "loss names itself");
}

/// 0/0 is the pre-coasting behaviour, and it has to be reachable for an A/B.
void test_zero_tolerance_is_the_old_behaviour() {
    hand_pointer::PinchConfig config;
    config.max_missing_ms = 0.0;
    config.min_missing_frames = 0;
    Rig rig(config);
    rig.feed(80.0, 6);
    rig.feed(30.0, 3);

    const auto lost = rig.drop();
    check(lost.released, "with no tolerance the first lost frame releases");
    check(lost.reason == hand_pointer::PinchReason::kNoHand, "loss names itself");

    // The same blink, on the old behaviour, is what used to swallow a click --
    // which is the whole reason test_dropout_while_armed_keeps_the_latch exists.
    Rig blind(config);
    blind.feed(80.0, 6);
    blind.drop();
    check(count_presses(blind.feed(30.0, 3)) == 0,
          "the old behaviour lost the click, so the latch test is not vacuous");
}

void test_reset_clears_everything() {
    Rig rig;
    rig.feed(80.0, 6);
    rig.feed(30.0, 3);
    rig.pinch.reset();
    check(rig.pinch.state() == hand_pointer::PinchState::kOpen, "reset reopens");
    check(rig.pinch.median_gap_mm() < 0.0, "reset empties the window");
    check(count_presses(rig.feed(30.0, 12)) == 0,
          "reset also clears the latch");
}

/// The ratio gate must move with the palm, because that is its whole purpose:
/// the detector reports the same hand 8.8% shorter on one capture than on
/// another (94.32 mm vs 86.11 mm, measured -- runbook 9.23), and every gap
/// shrinks with it. A fixed millimetre gate then means a different physical
/// gesture; a ratio gate does not.
void test_ratio_gate_scales_with_palm_length() {
    const auto press_gap = [](double palm_length_m, bool use_ratio) {
        hand_pointer::PinchConfig config;
        config.use_ratio_gate = use_ratio;
        config.median_window = 1;
        config.release_confirm_frames = 1;
        hand_pointer::PinchStateMachine machine(config);
        for (int i = 0; i < 3; ++i) {
            machine.update(hand(80.0, 0.18, 0.08, 0.001, palm_length_m));
        }
        for (int gap = 60; gap >= 30; gap -= 5) {
            const auto event = machine.update(
                hand(static_cast<double>(gap), 0.18, 0.08, 0.001, palm_length_m));
            if (event.pressed) {
                return gap;
            }
        }
        return -1;
    };

    // The z-only synthetic gap has zero image-plane gap, so the image gate
    // passes trivially and the relaxed 3D gate decides: 0.58 * 94 = 54.5 mm,
    // so 50 is the first 5 mm step below it (the old single 3D 0.48 gate
    // pressed at 45).
    check(press_gap(0.094, true) == 50, "a 94 mm palm presses at 50 mm");
    // 0.58 * 86 = 49.9 mm: 50 is still at the gate, 45 crosses it.
    check(press_gap(0.086, true) == 45, "an 86 mm palm presses at 45 mm");

    // The absolute gate ignores the palm, which is the behaviour being replaced.
    check(press_gap(0.094, false) == press_gap(0.086, false),
          "the absolute gate gives the same answer for both palms");

    // A degenerate palm falls back rather than dividing by noise.
    check(press_gap(0.0, true) == press_gap(0.0, false),
          "a missing palm falls back to the absolute gate");
}

/// Gate 1 clip 02's miss: at 52 cm the image-plane gap of a real pinch was
/// 28.7 mm (the same as MediaPipe's 27.9 mm), but the 3D gap was 63.6 mm
/// because thumb and index depth differed by 57 mm. The dual gate accepts it
/// (image gate 0.48, 3D gate 0.58); the old single 3D 0.48 gate did not.
void test_dual_gate_accepts_depth_inflated_pinch() {
    // Clip 02's wrist-to-index-MCP palm is about 116 mm (Mercury's
    // wrist-to-middle-MCP reading is 112.7 mm).
    constexpr double palm_m = 0.116;
    hand_pointer::PinchConfig config;
    config.median_window = 1;
    Rig rig(config);
    for (int frame = 0; frame < 4; ++frame) {
        rig.feed(hand_3d(81.0, 0.0, palm_m));  // open hand arms the latch
    }
    const auto close = rig.feed(hand_3d(28.7, 57.0, palm_m));
    check(close.pressed,
          "depth mismatch inflates the 3D gap, but the image gap is closed");
    check(rig.pinch.median_gap_mm() > 63.0 &&
              rig.pinch.median_gap_mm() < 64.5,
          "3D gap median still reports the inflated gap");
    check(rig.pinch.median_image_gap_mm() > 28.0 &&
              rig.pinch.median_image_gap_mm() < 29.5,
          "image-plane median reports the projected gap");
}

/// Clip 11's occlusion trap: a hand covers half the palm, shrinking the
/// projected thumb-index gap below the image gate (r2 = 0.45) while the depth
/// mismatch stays large (r3 = 0.636). The 3D gate has to block it.
void test_dual_gate_blocks_depth_inconsistent_occlusion() {
    constexpr double palm_m = 0.100;
    hand_pointer::PinchConfig config;
    config.median_window = 1;
    Rig rig(config);
    for (int frame = 0; frame < 4; ++frame) {
        rig.feed(hand_3d(70.0, 0.0, palm_m));
    }
    check(rig.pinch.state() == hand_pointer::PinchState::kOpen,
          "open image gap stays open");
    int presses = 0;
    hand_pointer::PinchEvent last;
    for (int frame = 0; frame < 6; ++frame) {
        last = rig.feed(hand_3d(45.0, 45.0, palm_m));
        presses += last.pressed ? 1 : 0;
    }
    check(presses == 0,
          "image gap below 0.48 but 3D gap above 0.58 must not press");
    check(last.reason == hand_pointer::PinchReason::kBetweenThresholds,
          "the 3D gate reports between-thresholds");
}

/// Release is the OR of the two release ratios: either gap opening is enough.
void test_dual_gate_releases_on_either_gap() {
    constexpr double palm_m = 0.110;
    hand_pointer::PinchConfig config;
    config.median_window = 1;
    config.release_confirm_frames = 1;
    Rig rig(config);
    rig.feed(hand_3d(81.0, 0.0, palm_m));
    check(rig.feed(hand_3d(28.0, 0.0, palm_m)).pressed, "closed gap presses");
    // Image gap 70 > release2 = 63.8 mm, while 3D gap 70 < release3 = 74.8 mm.
    const auto open = rig.feed(hand_3d(70.0, 0.0, palm_m));
    check(open.released, "the image-plane release gate is enough on its own");
    check(open.reason == hand_pointer::PinchReason::kReleased,
          "release names itself");
}

}  // namespace

int main() {
    test_press_needs_two_of_three_below_enter();
    test_the_five_frame_window_still_needs_three_of_five();
    test_latch_reports_one_press_per_close();
    test_hysteresis_needs_a_clear_open_before_release();
    test_one_open_frame_does_not_release();
    test_release_arms_again_but_refractory_blocks_fast_reclick();
    test_fist_does_not_press();
    test_unknown_palm_skips_the_extension_gate();
    test_bad_ray_gap_holds_state_and_does_not_feed_the_window();
    test_one_dropped_frame_is_not_an_open_hand();
    test_dropout_while_armed_keeps_the_latch();
    test_hole_length_is_measured_in_milliseconds();
    test_zero_tolerance_is_the_old_behaviour();
    test_reset_clears_everything();
    test_ratio_gate_scales_with_palm_length();
    test_dual_gate_accepts_depth_inflated_pinch();
    test_dual_gate_blocks_depth_inconsistent_occlusion();
    test_dual_gate_releases_on_either_gap();

    if (failures != 0) {
        std::cerr << failures << " test(s) failed\n";
        return 1;
    }

    std::cout << "pinch state machine tests passed\n";
    return 0;
}
