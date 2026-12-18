#include <cstdint>
#include <iostream>
#include <string_view>

#include "hand_pointer/gesture_stabilizer.h"

namespace {

int failures = 0;

void check(bool condition, std::string_view message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        ++failures;
    }
}

using hand_pointer::GestureDecision;
using hand_pointer::GestureReason;
using hand_pointer::GestureResult;
using hand_pointer::GestureStabilizer;
using hand_pointer::GestureStabilizerConfig;
using hand_pointer::HandGesture;

GestureResult make(HandGesture gesture) {
    GestureResult result;
    result.gesture = gesture;
    return result;
}

constexpr std::int64_t kMs = 1'000'000;  // ns per millisecond
constexpr std::int64_t kBase = 1'000'000'000;

/// Feed `count` copies of one gesture; returns the last decision.
GestureDecision feed(GestureStabilizer* stabilizer, HandGesture gesture,
                     int count, std::int64_t* timestamp_ns) {
    GestureDecision decision;
    for (int i = 0; i < count; ++i) {
        decision = stabilizer->update(make(gesture), *timestamp_ns);
        *timestamp_ns += 67 * kMs;
    }
    return decision;
}

void test_single_frame_flicker_is_ignored() {
    GestureStabilizer stabilizer;
    std::int64_t ts = kBase;
    feed(&stabilizer, HandGesture::kOpenPalm, 3, &ts);
    check(stabilizer.confirmed() == HandGesture::kOpenPalm,
          "three agreeing frames confirm the gesture");

    const auto flicker =
        feed(&stabilizer, HandGesture::kClosedFist, 1, &ts);
    check(flicker.gesture == HandGesture::kOpenPalm,
          "one Closed_Fist frame does not change the confirmed gesture");
    check(!flicker.changed, "a flicker is not reported as a change");
    check(flicker.votes == 3, "the incumbent still holds three votes");

    const auto back = feed(&stabilizer, HandGesture::kOpenPalm, 1, &ts);
    check(back.gesture == HandGesture::kOpenPalm && !back.changed,
          "returning to the confirmed gesture is silent");
}

void test_switch_needs_confirm_frames() {
    GestureStabilizer stabilizer;
    std::int64_t ts = kBase;
    feed(&stabilizer, HandGesture::kOpenPalm, 3, &ts);

    const auto first = feed(&stabilizer, HandGesture::kClosedFist, 1, &ts);
    check(first.gesture == HandGesture::kOpenPalm && !first.changed,
          "one Closed_Fist frame is not enough to switch");
    const auto second = feed(&stabilizer, HandGesture::kClosedFist, 1, &ts);
    check(second.gesture == HandGesture::kOpenPalm && !second.changed,
          "two Closed_Fist frames are not enough to switch");

    const auto third = feed(&stabilizer, HandGesture::kClosedFist, 1, &ts);
    check(third.gesture == HandGesture::kClosedFist,
          "the third Closed_Fist frame switches the confirmed gesture");
    check(third.changed, "the switch is reported once");
    check(third.reason == GestureReason::kSwitching,
          "the switch names its reason");
    check(third.votes == 3, "the new gesture holds three of five votes");

    const auto fourth = feed(&stabilizer, HandGesture::kClosedFist, 1, &ts);
    check(fourth.gesture == HandGesture::kClosedFist && !fourth.changed,
          "a settled gesture reports no further change");
    check(fourth.reason == GestureReason::kHolding,
          "a settled gesture is holding");
}

void test_none_is_a_candidate() {
    GestureStabilizer stabilizer;
    std::int64_t ts = kBase;
    feed(&stabilizer, HandGesture::kOpenPalm, 3, &ts);

    feed(&stabilizer, HandGesture::kNone, 2, &ts);
    check(stabilizer.confirmed() == HandGesture::kOpenPalm,
          "two None frames do not erase a confirmed gesture");
    const auto dropped = feed(&stabilizer, HandGesture::kNone, 1, &ts);
    check(dropped.gesture == HandGesture::kNone,
          "three None frames in the window drop the gesture");
    check(dropped.changed, "dropping to None is a change");
}

void test_interleaved_flicker_never_switches() {
    GestureStabilizer stabilizer;
    std::int64_t ts = kBase;
    feed(&stabilizer, HandGesture::kOpenPalm, 3, &ts);
    const HandGesture pattern[] = {
        HandGesture::kClosedFist, HandGesture::kOpenPalm,
        HandGesture::kClosedFist, HandGesture::kOpenPalm,
        HandGesture::kClosedFist, HandGesture::kOpenPalm,
        HandGesture::kClosedFist, HandGesture::kOpenPalm,
    };
    for (const auto gesture : pattern) {
        const auto decision = feed(&stabilizer, gesture, 1, &ts);
        check(decision.gesture == HandGesture::kOpenPalm,
              "alternating frames never unseat the confirmed gesture");
        check(!decision.changed, "alternating frames report no change");
    }

    // The window still holds Closed_Fist votes from the alternation, so two
    // consecutive Closed_Fist frames complete both conditions (majority in the
    // window and a trailing run).
    feed(&stabilizer, HandGesture::kClosedFist, 1, &ts);
    check(stabilizer.confirmed() == HandGesture::kOpenPalm,
          "one Closed_Fist frame after the alternation still does not switch");
    const auto switched = feed(&stabilizer, HandGesture::kClosedFist, 1, &ts);
    check(switched.gesture == HandGesture::kClosedFist && switched.changed,
          "a run of Closed_Fist frames inside the window switches");
}

void test_none_interleaved_transition_still_switches() {
    // A hand closing is often classified Closed_Fist / None / Closed_Fist:
    // the run is broken by None, but the window still holds the Closed_Fist
    // majority, so the switch lands on the first two-in-a-row frame instead
    // of stalling until None stops appearing.
    GestureStabilizer stabilizer;
    std::int64_t ts = kBase;
    feed(&stabilizer, HandGesture::kOpenPalm, 3, &ts);
    feed(&stabilizer, HandGesture::kClosedFist, 2, &ts);
    feed(&stabilizer, HandGesture::kNone, 1, &ts);
    const auto after_first =
        feed(&stabilizer, HandGesture::kClosedFist, 1, &ts);
    check(after_first.gesture == HandGesture::kOpenPalm,
          "the None broke the run, so the first Closed_Fist frame holds");
    const auto after_second =
        feed(&stabilizer, HandGesture::kClosedFist, 1, &ts);
    check(after_second.gesture == HandGesture::kClosedFist &&
              after_second.changed,
          "two consecutive Closed_Fist frames with a window majority switch");
}

void test_window_filling_reports_filling() {
    GestureStabilizer stabilizer;
    std::int64_t ts = kBase;
    const auto first = feed(&stabilizer, HandGesture::kOpenPalm, 1, &ts);
    check(first.gesture == HandGesture::kNone,
          "one frame cannot confirm anything");
    check(first.reason == GestureReason::kFillingWindow,
          "the first frame reports the window as filling");
    check(first.votes == 0, "the confirmed kNone has no votes yet");

    const auto second = feed(&stabilizer, HandGesture::kOpenPalm, 1, &ts);
    check(second.gesture == HandGesture::kNone &&
              second.reason == GestureReason::kFillingWindow,
          "two frames still cannot confirm anything");

    const auto third = feed(&stabilizer, HandGesture::kOpenPalm, 1, &ts);
    check(third.gesture == HandGesture::kOpenPalm && third.changed,
          "the third agreeing frame confirms");
}

void test_coasting_holds_through_short_hole() {
    GestureStabilizer stabilizer;
    std::int64_t ts = kBase;
    feed(&stabilizer, HandGesture::kOpenPalm, 3, &ts);
    ts += 67 * kMs;

    const auto hole = stabilizer.update_missing(ts);
    check(hole.coasting, "a missing frame inside the tolerance is coasting");
    check(hole.gesture == HandGesture::kOpenPalm && !hole.changed,
          "coasting keeps the confirmed gesture");
    check(hole.reason == GestureReason::kCoasting, "coasting names its reason");

    const auto hole2 = stabilizer.update_missing(ts + 100 * kMs);
    check(hole2.coasting && hole2.gesture == HandGesture::kOpenPalm,
          "a 100 ms hole is still coasted");
    check(hole2.votes == 3, "the vote window survives a short hole");

    // The window survived, so two more Closed_Fist frames after the hole
    // plus one before it complete the majority.
    const auto resumed =
        stabilizer.update(make(HandGesture::kClosedFist), ts + 150 * kMs);
    check(!resumed.coasting, "a real frame ends the hole");
    check(stabilizer.missing_frames() == 0 && stabilizer.missing_ms() == 0.0,
          "a real frame resets the hole counters");
    check(resumed.gesture == HandGesture::kOpenPalm,
          "the first frame after a short hole still holds");
}

void test_long_hole_drops_gesture_and_window() {
    GestureStabilizer stabilizer;
    std::int64_t ts = kBase;
    feed(&stabilizer, HandGesture::kOpenPalm, 3, &ts);

    const auto early = stabilizer.update_missing(ts);
    check(early.coasting, "the first missing frame is coasted");
    const auto late = stabilizer.update_missing(ts + 500 * kMs);
    check(late.reason == GestureReason::kLost, "past max_missing_ms is lost");
    check(late.gesture == HandGesture::kNone, "a long hole drops the gesture");
    check(late.changed, "dropping the gesture is a change");
    check(!late.coasting, "a lost hole is not coasting");
    check(stabilizer.window_size() == 0,
          "a long hole clears the stale vote window");

    const auto first_back =
        stabilizer.update(make(HandGesture::kOpenPalm), ts + 600 * kMs);
    check(first_back.gesture == HandGesture::kNone,
          "after a long hole the hand has to earn confirmation again");
    check(first_back.reason == GestureReason::kFillingWindow,
          "the refilled window starts empty");
}

void test_min_missing_frames_floor() {
    GestureStabilizerConfig config;
    config.max_missing_ms = 100.0;
    config.min_missing_frames = 3;
    GestureStabilizer stabilizer(config);
    std::int64_t ts = kBase;
    feed(&stabilizer, HandGesture::kOpenPalm, 3, &ts);

    check(stabilizer.update_missing(ts).coasting,
          "the first missing frame is coasted");
    check(stabilizer.update_missing(ts + 600 * kMs).coasting,
          "a slow frame interval cannot skip the missing-frame floor");
    const auto third = stabilizer.update_missing(ts + 1200 * kMs);
    check(third.reason == GestureReason::kLost,
          "once the floor is met and the duration is past, the gesture is lost");
}

void test_confirm_frames_clamped_to_majority() {
    GestureStabilizerConfig config;
    config.window_frames = 5;
    config.confirm_frames = 2;  // below half the window: would allow ties
    GestureStabilizer stabilizer(config);
    std::int64_t ts = kBase;
    feed(&stabilizer, HandGesture::kOpenPalm, 3, &ts);
    feed(&stabilizer, HandGesture::kClosedFist, 2, &ts);
    check(stabilizer.confirmed() == HandGesture::kOpenPalm,
          "a confirmation count below the majority is clamped up to it");
    const auto third = feed(&stabilizer, HandGesture::kClosedFist, 1, &ts);
    check(third.gesture == HandGesture::kClosedFist,
          "a strict majority still switches");

    // A one-frame window with one confirmation frame is the degenerate
    // "no smoothing" setting and still works.
    GestureStabilizerConfig single;
    single.window_frames = 1;
    single.confirm_frames = 1;
    GestureStabilizer immediate(single);
    const auto decision = immediate.update(make(HandGesture::kVictory), ts);
    check(decision.gesture == HandGesture::kVictory && decision.changed,
          "a one-frame window switches on the first frame");
}

void test_reset_clears_everything() {
    GestureStabilizer stabilizer;
    std::int64_t ts = kBase;
    feed(&stabilizer, HandGesture::kOpenPalm, 3, &ts);
    stabilizer.update_missing(ts);
    stabilizer.reset();
    check(stabilizer.confirmed() == HandGesture::kNone,
          "reset drops the confirmed gesture");
    check(stabilizer.window_size() == 0, "reset clears the vote window");
    check(stabilizer.missing_frames() == 0, "reset clears the hole counters");

    const auto after = feed(&stabilizer, HandGesture::kOpenPalm, 1, &ts);
    check(after.gesture == HandGesture::kNone &&
              after.reason == GestureReason::kFillingWindow,
          "after reset the first frame is filling the window again");
}

}  // namespace

int main() {
    test_single_frame_flicker_is_ignored();
    test_switch_needs_confirm_frames();
    test_none_is_a_candidate();
    test_interleaved_flicker_never_switches();
    test_none_interleaved_transition_still_switches();
    test_window_filling_reports_filling();
    test_coasting_holds_through_short_hole();
    test_long_hole_drops_gesture_and_window();
    test_min_missing_frames_floor();
    test_confirm_frames_clamped_to_majority();
    test_reset_clears_everything();

    if (failures != 0) {
        std::cerr << failures << " test(s) failed\n";
        return 1;
    }
    std::cout << "gesture stabilizer tests passed\n";
    return 0;
}
