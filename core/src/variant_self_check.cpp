#include "hand_pointer/variant_self_check.h"

namespace hand_pointer {

void VariantTrialStats::observe(bool raw_hit, bool clahe_hit) {
    ++frames;
    if (raw_hit) {
        ++raw_hits;
    }
    if (clahe_hit) {
        ++clahe_hits;
    }
    if (raw_hit && clahe_hit) {
        ++both_hits;
    } else if (raw_hit) {
        ++raw_wins;
    } else if (clahe_hit) {
        ++clahe_wins;
    }
}

const char* VariantDecision::kind_name() const {
    switch (kind) {
        case VariantDecisionKind::kLockRaw:
            return "lock_raw";
        case VariantDecisionKind::kLockClahe:
            return "lock_clahe";
        case VariantDecisionKind::kKeepBoth:
            return "keep_both";
        case VariantDecisionKind::kUndetermined:
            return "undetermined";
    }
    return "undetermined";
}

VariantDecision decide_variant(const VariantTrialStats& stats,
                               bool legacy_prefers_raw) {
    VariantDecision decision;
    decision.informative_frames = stats.informative_frames();
    decision.decisive_frames = stats.decisive_frames();

    if (decision.informative_frames == 0) {
        // No frame had a candidate from either variant: the window says
        // nothing about the variants (hand absent or out of range) and must
        // not be read as a preference for either.
        decision.kind = VariantDecisionKind::kUndetermined;
        return decision;
    }

    decision.raw_coverage =
        static_cast<double>(stats.raw_hits) / decision.informative_frames;
    decision.clahe_coverage =
        static_cast<double>(stats.clahe_hits) / decision.informative_frames;

    if (decision.informative_frames < kMinVariantInformativeFrames) {
        // Too few informative frames to lock a construction-time choice.
        decision.kind = VariantDecisionKind::kUndetermined;
        return decision;
    }

    const bool raw_ok = decision.raw_coverage >= kVariantLockWinRate;
    const bool clahe_ok = decision.clahe_coverage >= kVariantLockWinRate;
    if (legacy_prefers_raw) {
        if (raw_ok) {
            decision.kind = VariantDecisionKind::kLockRaw;
        } else if (clahe_ok) {
            decision.kind = VariantDecisionKind::kLockClahe;
        } else {
            decision.kind = VariantDecisionKind::kKeepBoth;
        }
    } else {
        if (clahe_ok) {
            decision.kind = VariantDecisionKind::kLockClahe;
        } else if (raw_ok) {
            decision.kind = VariantDecisionKind::kLockRaw;
        } else {
            decision.kind = VariantDecisionKind::kKeepBoth;
        }
    }
    return decision;
}

}  // namespace hand_pointer
