#pragma once

namespace hand_pointer {

/// P1-9: startup self-check for the per-eye image variant.
///
/// `MediaPipeHandDetectorConfig::VariantMode` used to be assigned by hand:
/// left eye raw, right eye CLAHE, measured on one CV10. That split is a
/// property of the individual unit (eye brightness, haze, firmware exposure),
/// and when it is wrong the failure mode is total -- `accepted = 0` -- rather
/// than a dip in precision. So the assignment is discovered at startup
/// instead: run both variants on both eyes for a short window, count how
/// often each variant produces candidates on each eye, then lock each eye to
/// the variant that carries it.
///
/// This file holds the pure decision logic, kept apart from MediaPipe so it
/// can be unit tested without a model or a device.

/// Coverage (share of informative frames where the variant produced a
/// candidate) a variant needs to be locked alone.
inline constexpr double kVariantLockWinRate = 0.80;
/// Below this many informative frames a window is not trusted to lock
/// anything: the outcome is "undetermined" and both variants stay enabled.
/// A couple of frames at startup can be warm-up artefacts and must not decide
/// a construction-time choice.
inline constexpr int kMinVariantInformativeFrames = 8;

/// Per-eye tally over the startup probe window.
struct VariantTrialStats {
    /// Frames where the detector actually ran (timestamp not dropped).
    int frames = 0;
    int raw_hits = 0;
    int clahe_hits = 0;
    /// Frames where raw produced a candidate and CLAHE did not.
    int raw_wins = 0;
    /// Frames where CLAHE produced a candidate and raw did not.
    int clahe_wins = 0;
    /// Frames where both variants produced a candidate.
    int both_hits = 0;

    void observe(bool raw_hit, bool clahe_hit);

    /// Frames where at least one variant produced a candidate. Coverage is
    /// taken over these: a frame where neither variant saw the hand says
    /// nothing about which variant is better.
    int informative_frames() const {
        return raw_wins + clahe_wins + both_hits;
    }
    /// Frames that distinguish the variants (exactly one produced a
    /// candidate).
    int decisive_frames() const { return raw_wins + clahe_wins; }
};

enum class VariantDecisionKind {
    /// This variant covered >= kVariantLockWinRate of the informative frames.
    kLockRaw,
    kLockClahe,
    /// Neither variant reaches the lock threshold (e.g. each covers only
    /// half of the frames, 40-60%): both are genuinely useful, keep kBoth.
    kKeepBoth,
    /// Nothing usable came out of the window (hand absent, too few frames):
    /// do not guess, keep kBoth and report the state.
    kUndetermined,
};

struct VariantDecision {
    VariantDecisionKind kind = VariantDecisionKind::kUndetermined;
    double raw_coverage = 0.0;
    double clahe_coverage = 0.0;
    int informative_frames = 0;
    int decisive_frames = 0;

    const char* kind_name() const;
};

/// Decide what one eye's detector should run, from its probe window tally.
///
/// `legacy_prefers_raw` is the eye's hand-measured default on CV10 (left eye
/// raw = true, right eye CLAHE = false). When both variants clear the lock
/// threshold -- typical when the hand is held close and well lit, so both
/// images work -- the legacy variant is kept. The probe cannot tell a
/// hardware preference from an easy pose, and flipping away from the
/// measured default on a one-frame coverage difference is how a close-range
/// startup would lock the variant that fails at arm's length. The legacy
/// variant is only abandoned when it actually fails on this unit.
VariantDecision decide_variant(const VariantTrialStats& stats,
                               bool legacy_prefers_raw);

}  // namespace hand_pointer
