#include <iostream>
#include <string_view>

#include "hand_pointer/variant_self_check.h"

namespace {

int failures = 0;

void check(bool condition, std::string_view message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        ++failures;
    }
}

using hand_pointer::decide_variant;
using hand_pointer::VariantDecisionKind;
using hand_pointer::VariantTrialStats;

/// Feed `frames` samples with the given hit pattern.
VariantTrialStats feed(int frames, bool raw_hit, bool clahe_hit) {
    VariantTrialStats stats;
    for (int i = 0; i < frames; ++i) {
        stats.observe(raw_hit, clahe_hit);
    }
    return stats;
}

void test_cv10_split_matches_hand_measurement() {
    // On the current CV10 the left eye is carried by raw and the right eye by
    // CLAHE (the pre-P1-9 hardcoded assignment). The window sees only the
    // winning variant answer on each eye.
    const auto left = decide_variant(feed(30, true, false), true);
    const auto right = decide_variant(feed(30, false, true), false);
    check(left.kind == VariantDecisionKind::kLockRaw,
          "left eye locks raw when only raw answers");
    check(right.kind == VariantDecisionKind::kLockClahe,
          "right eye locks CLAHE when only CLAHE answers");
    check(left.raw_coverage == 1.0 && left.clahe_coverage == 0.0,
          "left coverages are 1.0 / 0.0");
    check(left.informative_frames == 30 && left.decisive_frames == 30,
          "every frame was informative and decisive");
}

void test_opposite_assignment_is_corrected() {
    // Simulates another unit whose eyes want the opposite split: the
    // self-check must lock the opposite assignment instead of the legacy one.
    const auto left = decide_variant(feed(25, false, true), true);
    const auto right = decide_variant(feed(25, true, false), false);
    check(left.kind == VariantDecisionKind::kLockClahe,
          "left eye locks CLAHE on the reversed unit");
    check(right.kind == VariantDecisionKind::kLockRaw,
          "right eye locks raw on the reversed unit");
}

void test_close_rates_keep_both() {
    // Each variant carries half the frames (40-60% coverage): both are
    // genuinely useful and neither may be dropped.
    VariantTrialStats stats;
    for (int i = 0; i < 15; ++i) {
        stats.observe(true, false);
    }
    for (int i = 0; i < 15; ++i) {
        stats.observe(false, true);
    }
    const auto left = decide_variant(stats, true);
    const auto right = decide_variant(stats, false);
    check(left.kind == VariantDecisionKind::kKeepBoth &&
              right.kind == VariantDecisionKind::kKeepBoth,
          "50/50 split keeps both variants regardless of legacy preference");
    check(left.raw_coverage == 0.5 && left.clahe_coverage == 0.5,
          "close coverages are 0.5 / 0.5");
}

void test_lock_threshold_boundary() {
    // 24 of 30 informative frames = 0.80 exactly, which meets the threshold.
    VariantTrialStats at_line;
    for (int i = 0; i < 24; ++i) {
        at_line.observe(true, false);
    }
    for (int i = 0; i < 6; ++i) {
        at_line.observe(false, true);
    }
    const auto locked = decide_variant(at_line, true);
    check(locked.kind == VariantDecisionKind::kLockRaw,
          "0.80 coverage locks the variant");
    check(locked.raw_coverage == 0.8, "coverage is 0.8 at the boundary");

    // 23 of 30 = 0.7667 is below the line: keep both.
    VariantTrialStats below;
    for (int i = 0; i < 23; ++i) {
        below.observe(true, false);
    }
    for (int i = 0; i < 7; ++i) {
        below.observe(false, true);
    }
    const auto kept = decide_variant(below, true);
    check(kept.kind == VariantDecisionKind::kKeepBoth,
          "0.7667 coverage keeps both variants");
}

void test_hand_absent_is_undetermined() {
    // No hand in view: neither variant ever answers. That is a hand-position
    // problem, not a variant preference, so the decision must not lock.
    const auto left = decide_variant(feed(30, false, false), true);
    const auto right = decide_variant(feed(30, false, false), false);
    check(left.kind == VariantDecisionKind::kUndetermined &&
              right.kind == VariantDecisionKind::kUndetermined,
          "all-zero window is undetermined on both eyes");
    check(left.informative_frames == 0 && left.decisive_frames == 0,
          "no informative frames");
    check(std::string_view(left.kind_name()) == "undetermined",
          "kind name is undetermined");
}

void test_both_hitting_locks_legacy_variant() {
    // Both variants see the hand every frame (typical close-up live pose):
    // both cover 100%, so the eye's legacy variant is kept rather than
    // flipping on noise -- either one alone is sufficient.
    const auto left = decide_variant(feed(30, true, true), true);
    const auto right = decide_variant(feed(30, true, true), false);
    check(left.kind == VariantDecisionKind::kLockRaw,
          "left eye keeps raw when both variants cover everything");
    check(right.kind == VariantDecisionKind::kLockClahe,
          "right eye keeps CLAHE when both variants cover everything");
    check(left.raw_coverage == 1.0 && left.clahe_coverage == 1.0,
          "both coverages are 1.0");
    check(left.informative_frames == 30 && left.decisive_frames == 0,
          "30 informative frames, 0 decisive");
}

void test_legacy_preferred_when_both_viable() {
    // Live close-range window (2026-12-15): left raw 11/12, CLAHE 12/12;
    // right both 14/14. Both clear 80%, so the legacy variant is kept even
    // when the other has a slightly higher coverage -- the probe cannot tell
    // an easy pose from a hardware preference.
    VariantTrialStats left;
    for (int i = 0; i < 11; ++i) {
        left.observe(true, true);
    }
    left.observe(false, true);  // one CLAHE-only frame
    const auto left_decision = decide_variant(left, true);
    check(left_decision.informative_frames == 12,
          "11 both-hit + 1 CLAHE-only = 12 informative frames");
    check(left_decision.raw_coverage > 0.9 &&
              left_decision.clahe_coverage == 1.0,
          "raw 11/12, CLAHE 12/12");
    check(left_decision.kind == VariantDecisionKind::kLockRaw,
          "legacy raw kept when both variants clear the threshold");

    const auto right = decide_variant(feed(14, true, true), false);
    check(right.kind == VariantDecisionKind::kLockClahe,
          "legacy CLAHE kept on the right eye when both cover everything");
}

void test_legacy_abandoned_when_it_fails() {
    // If the legacy variant does not cover the window on this unit, the
    // other variant takes over even though it is not the legacy choice.
    VariantTrialStats left;
    for (int i = 0; i < 20; ++i) {
        left.observe(false, true);
    }
    for (int i = 0; i < 2; ++i) {
        left.observe(true, true);
    }
    const auto decision = decide_variant(left, true);
    check(decision.informative_frames == 22,
          "20 CLAHE-only + 2 both-hit = 22 informative frames");
    check(decision.raw_coverage < 0.1 && decision.clahe_coverage == 1.0,
          "legacy raw barely covers the window");
    check(decision.kind == VariantDecisionKind::kLockClahe,
          "CLAHE locks when legacy raw fails");
}

void test_too_few_informative_frames_is_undetermined() {
    // A window cut short (slow startup, short replay) must not lock on a
    // handful of frames, even if one variant is perfect in them.
    const auto left = decide_variant(feed(5, true, false), true);
    const auto right = decide_variant(feed(5, false, true), false);
    check(left.kind == VariantDecisionKind::kUndetermined &&
              right.kind == VariantDecisionKind::kUndetermined,
          "fewer than the minimum informative frames is undetermined");
}

void test_mixed_frames_use_union_coverage() {
    // 22 raw-only, 4 CLAHE-only, 4 both -> 30 informative frames;
    // raw covers 26/30 = 0.867, CLAHE 8/30 = 0.267 -> lock raw.
    VariantTrialStats stats;
    for (int i = 0; i < 22; ++i) {
        stats.observe(true, false);
    }
    for (int i = 0; i < 4; ++i) {
        stats.observe(false, true);
    }
    for (int i = 4; i > 0; --i) {
        stats.observe(true, true);
    }
    check(stats.raw_hits == 26 && stats.clahe_hits == 8,
          "hit tallies include both-hit frames");
    check(stats.raw_wins == 22 && stats.clahe_wins == 4 &&
              stats.both_hits == 4,
          "win tallies split into raw / clahe / both");
    check(stats.informative_frames() == 30 && stats.decisive_frames() == 26,
          "informative counts both-hit frames, decisive excludes them");
    const auto decision = decide_variant(stats, false);
    check(decision.kind == VariantDecisionKind::kLockRaw,
          "raw locks on 26/30 coverage even with the other legacy");
    check(decision.raw_coverage > 0.86 && decision.raw_coverage < 0.87,
          "raw coverage is 26/30");
}

}  // namespace

int main() {
    test_cv10_split_matches_hand_measurement();
    test_opposite_assignment_is_corrected();
    test_close_rates_keep_both();
    test_lock_threshold_boundary();
    test_hand_absent_is_undetermined();
    test_both_hitting_locks_legacy_variant();
    test_legacy_preferred_when_both_viable();
    test_legacy_abandoned_when_it_fails();
    test_too_few_informative_frames_is_undetermined();
    test_mixed_frames_use_union_coverage();
    if (failures == 0) {
        std::cout << "variant_self_check: all tests passed\n";
    }
    return failures == 0 ? 0 : 1;
}
