#include "hand_pointer/gesture_stabilizer.h"

#include <algorithm>

namespace hand_pointer {
namespace {
constexpr int kGestureCount = 8;
}  // namespace

const char* gesture_reason_text(GestureReason reason) {
    switch (reason) {
        case GestureReason::kFillingWindow:
            return "filling_window";
        case GestureReason::kHolding:
            return "holding";
        case GestureReason::kSwitching:
            return "switching";
        case GestureReason::kCoasting:
            return "coasting";
        case GestureReason::kLost:
            return "lost";
    }
    return "unknown";
}

GestureStabilizer::GestureStabilizer(GestureStabilizerConfig config)
    : config_(config) {
    config_.window_frames =
        std::clamp(config_.window_frames, 1, kMaxWindowFrames);
    // Majority-or-stricter: at or below half the window two gestures could
    // both pass on the same window.
    const int min_confirm = config_.window_frames / 2 + 1;
    config_.confirm_frames =
        std::clamp(config_.confirm_frames, min_confirm, config_.window_frames);
    config_.min_missing_frames = std::max(config_.min_missing_frames, 0);
    config_.max_missing_ms = std::max(config_.max_missing_ms, 0.0);
    config_.min_run_frames =
        std::clamp(config_.min_run_frames, 1, config_.confirm_frames);
}

void GestureStabilizer::clear_window() {
    window_.fill(HandGesture::kNone);
    head_ = 0;
    count_ = 0;
}

void GestureStabilizer::reset() {
    clear_window();
    confirmed_ = HandGesture::kNone;
    last_raw_ = HandGesture::kNone;
    run_ = 0;
    missing_frames_ = 0;
    missing_ms_ = 0.0;
    in_hole_ = false;
    hole_start_ns_ = 0;
}

int GestureStabilizer::count_votes(HandGesture gesture) const {
    int votes = 0;
    for (int i = 0; i < count_; ++i) {
        if (window_[i] == gesture) {
            ++votes;
        }
    }
    return votes;
}

GestureDecision GestureStabilizer::update(const GestureResult& result,
                                          std::int64_t timestamp_ns) {
    missing_frames_ = 0;
    missing_ms_ = 0.0;
    in_hole_ = false;
    hole_start_ns_ = 0;
    window_[head_] = result.gesture;
    head_ = (head_ + 1) % config_.window_frames;
    if (count_ < config_.window_frames) {
        ++count_;
    }
    if (result.gesture == last_raw_) {
        ++run_;
    } else {
        last_raw_ = result.gesture;
        run_ = 1;
    }
    return finish(result.gesture, false, timestamp_ns);
}

GestureDecision GestureStabilizer::update_missing(std::int64_t timestamp_ns) {
    ++missing_frames_;
    // A missing frame breaks the trailing run: the next real frame starts a
    // new run of one, even if it matches the last gesture seen before the hole.
    last_raw_ = HandGesture::kNone;
    run_ = 0;
    if (!in_hole_) {
        in_hole_ = true;
        hole_start_ns_ = timestamp_ns;
    }
    missing_ms_ = static_cast<double>(timestamp_ns - hole_start_ns_) / 1e6;
    if (missing_ms_ < 0.0) {
        missing_ms_ = 0.0;  // out-of-order timestamp: never report a negative hole
    }
    return finish(HandGesture::kNone, true, timestamp_ns);
}

GestureDecision GestureStabilizer::finish(HandGesture raw, bool missing,
                                          std::int64_t /*timestamp_ns*/) {
    GestureDecision decision;
    decision.raw = raw;

    if (missing) {
        const bool past_ms = missing_ms_ > config_.max_missing_ms;
        const bool past_frames = missing_frames_ >= config_.min_missing_frames;
        if (past_ms && past_frames) {
            // The hole is long enough to be "the hand is gone", not "a frame
            // was dropped". Drop the gesture and the stale votes with it, so
            // the hand's return has to earn the confirmation again.
            clear_window();
            decision.reason = GestureReason::kLost;
            if (confirmed_ != HandGesture::kNone) {
                confirmed_ = HandGesture::kNone;
                decision.changed = true;
            }
            decision.gesture = confirmed_;
            decision.votes = 0;
            return decision;
        }
        decision.coasting = true;
        decision.gesture = confirmed_;
        decision.votes = count_votes(confirmed_);
        decision.reason = GestureReason::kCoasting;
        return decision;
    }

    // Majority vote over the window. The incumbent starts as the best so it
    // wins ties: a switch needs a strict majority, not just a plurality.
    HandGesture best = confirmed_;
    int best_votes = count_votes(confirmed_);
    for (int g = 0; g < kGestureCount; ++g) {
        const auto candidate = static_cast<HandGesture>(g);
        if (candidate == confirmed_) {
            continue;
        }
        const int votes = count_votes(candidate);
        if (votes > best_votes) {
            best_votes = votes;
            best = candidate;
        }
    }

    // The incumbent starts as the best so it wins ties: a switch needs a
    // strict majority, not just a plurality. A candidate that holds the
    // majority but is not the trailing run (A/B/A/B/A) is not promoted.
    const bool run_holds = best == raw && run_ >= config_.min_run_frames;
    if (best != confirmed_ && best_votes >= config_.confirm_frames &&
        run_holds) {
        confirmed_ = best;
        decision.changed = true;
        decision.reason = GestureReason::kSwitching;
    } else if (best_votes >= config_.confirm_frames) {
        decision.reason = GestureReason::kHolding;
    } else {
        decision.reason = count_ < config_.window_frames
                              ? GestureReason::kFillingWindow
                              : GestureReason::kHolding;
    }
    decision.gesture = confirmed_;
    decision.votes = count_votes(confirmed_);
    return decision;
}

}  // namespace hand_pointer
