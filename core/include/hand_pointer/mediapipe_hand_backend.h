#pragma once

#include <memory>
#include <string>

#include "hand_pointer/hand_backend.h"

namespace hand_pointer {

struct MediaPipeHandDetectorConfig {
    std::string model_path;
    int max_hands = 2;
    float min_hand_detection_confidence = 0.5F;
    float min_hand_presence_confidence = 0.5F;
    float min_tracking_confidence = 0.5F;
    bool swap_handedness = false;
    /// Which image variants this detector runs.
    ///
    /// The hand arrives as a dark silhouette against an over-exposed
    /// background, and the two eyes do not want the same treatment. Measured
    /// 2026-12-14 on `c3fix.hvrds` with a per-view dump of what each variant
    /// returned (`HP_DEBUG_VARIANT=1`), the split is consistent frame to frame:
    ///
    /// | eye | raw | CLAHE |
    /// |---|---|---|
    /// | left  | 0 candidates | 0.78-0.96 confidence |
    /// | right | 0.59-0.85 confidence | 0 candidates |
    ///
    /// So the right eye is the dimmer, hazier one (runbook §9.12) and it is the
    /// raw image that carries it; the left eye needs the CLAHE boost. Running
    /// both variants on both eyes therefore computes two answers per frame that
    /// are provably discarded -- and at ~50 ms per inference that is the single
    /// largest cost in the pipeline.
    ///
    /// Anything other than `kBoth` must be settled per eye before the detector
    /// is built: one variant is fed every frame or not built at all. An
    /// intermittently fed tracker loses its temporal lock and detects worse than
    /// either variant run alone, which is why this is a construction-time choice
    /// rather than a per-frame fallback.
    enum class VariantMode {
        /// Both variants, every frame. Correct on any camera, twice the cost.
        kBoth,
        /// CLAHE image only. What the left eye wants on CV10.
        kClaheOnly,
        /// Raw image only. What the right eye wants on CV10.
        kRawOnly,
    };
    VariantMode variant_mode = VariantMode::kBoth;
    /// Drive the landmarkers in live-stream mode (`DetectAsync` + result
    /// callback) instead of one blocking `DetectForVideo` per frame.
    ///
    /// The blocking call costs the sum of every inference in the frame: raw
    /// then CLAHE, left eye then right eye. Live-stream mode makes each
    /// inference a separate in-flight job, so the four of them overlap and the
    /// frame costs the slowest one instead. That is the frame-rate lever that
    /// needs no new hardware and no model change.
    ///
    /// `false` keeps the old synchronous path, which is what an A/B on the same
    /// recording needs to prove the pixels are unchanged.
    bool use_live_stream = true;
    /// Run the landmarkers on the GPU delegate instead of the CPU one.
    ///
    /// Every frame costs four inferences -- raw and CLAHE, left eye and right
    /// eye -- and on this phone the CPU delegate needs ~70 ms for each, which
    /// caps the whole pipeline at ~7 Hz. At 7 Hz a release lands two frames
    /// after the pinch, i.e. 286 ms, which is the difference between a pointer
    /// and a demo. The graph already has a GL context (the log shows EGL up on
    /// an Adreno 740 before the first frame), so the delegate is the only thing
    /// standing between the current rate and the hardware.
    ///
    /// Kept switchable because a GPU delegate is allowed to produce slightly
    /// different landmarks: the A/B has to be run on the same recording with
    /// `both_rate` and the 3D precision as the guard, never on rate alone.
    bool use_gpu = true;
    /// How long a single live-stream result may take before the frame counts as
    /// lost. Generous on purpose: a thermal-throttled phone still finishes, and
    /// a timeout here means the graph dropped the packet, which is a bug rather
    /// than slow hardware.
    int result_timeout_ms = 5000;

    /// Re-run the palm detector on a zoomed crop when this eye reports nothing
    /// but another eye saw the hand.
    ///
    /// The palm detector's input is 192x192. On this rig a hand at 45cm lands
    /// on about 13px there, so the whole decision rests on a handful of pixels;
    /// hand8's right eye loses a fully visible flat palm for 72 consecutive
    /// frames while the left eye never does. Cropping 320x320 around the
    /// position predicted from the other eye doubles the hand to ~27px in the
    /// same 192px input, which attacks the scale rather than the threshold.
    ///
    /// It is deliberately *not* a lower threshold on the full frame: that A/B
    /// put hand7 from 3 presses to 4 (a false event) at 0.45 and drifted every
    /// landmark by millimetres at 0.35. The crop is only taken when one eye is
    /// empty and the other is not, so an eye that never fails never pays for it
    /// -- `roi_attempts = 0` on hand7 is that claim, measured.
    ///
    /// Off by default because it does not pay: on hand8's dropout it recovers
    /// 1 frame of 222 (0.6441 -> 0.6486) and never reaches the 0.90 line. The
    /// mechanism is sound and costs nothing when both eyes see the hand, so it
    /// is kept behind the switch for a detector whose anchor scales cover a
    /// larger hand -- see docs/android-capture-runbook.md 9.13 for the sweep.
    bool use_roi_retry = false;
    /// Confidence for the zoom detector. Lower than the front-end gate on
    /// purpose: the crop only happens when the other eye already found a hand at
    /// this position, so a weak answer here is corroborated rather than free to
    /// invent one, and the pairer's geometry gates still decide the frame.
    float roi_min_detection_confidence = 0.35F;
};

/// What each image variant returned on the most recent `detect()` call.
///
/// P1-9's startup self-check needs to know which variant actually produced a
/// candidate per eye while both are running, which is otherwise hidden by the
/// winner selection. `evaluated` is false when the call returned early (bad
/// input or a repeated timestamp), so a skipped frame is not counted as a
/// frame where neither variant saw the hand.
struct VariantFrameReport {
    bool evaluated = false;
    bool raw_available = false;
    bool raw_hit = false;
    bool enhanced_available = false;
    bool enhanced_hit = false;
};

class __attribute__((visibility("default"))) MediaPipeSingleViewDetector final
    : public SingleViewHandDetector {
public:
    ~MediaPipeSingleViewDetector() override;

    static std::unique_ptr<MediaPipeSingleViewDetector> create(
        MediaPipeHandDetectorConfig config,
        std::string* error);

    bool detect(const std::uint8_t* y8,
                int width,
                int height,
                int stride,
                std::int64_t timestamp_ns,
                std::vector<HandCandidate>* candidates,
                std::string* error) override;

    bool detect_in_region(const std::uint8_t* y8,
                          int width,
                          int height,
                          int stride,
                          const Eigen::Vector2d& centre_px,
                          int size_px,
                          std::vector<HandCandidate>* candidates,
                          std::string* error) override;

    /// How many zoom retries this eye has run, and how many of them found a
    /// hand. Exposed for the A/B: `roi_attempts = 0` on a clean capture is the
    /// proof that the retry path cannot have influenced it.
    std::uint64_t roi_attempts() const;
    std::uint64_t roi_hits() const;

    /// Per-variant outcome of the last full-frame `detect()` call. Only
    /// meaningful while both variants run (the startup self-check window);
    /// with a single-variant mode the absent variant reports
    /// `available = false`.
    VariantFrameReport last_variant_report() const;

    /// P1-9: lock this detector to one variant after the startup probe window.
    ///
    /// `kBoth` is a no-op (both stay enabled, which is the fallback when the
    /// window cannot decide). Locking to `kRawOnly` / `kClaheOnly` closes and
    /// destroys the losing variant's landmarker so it is never fed again; the
    /// winner's landmarker has been fed every frame since creation and keeps
    /// its temporal tracking lock across the switch.
    ///
    /// Locking in place rather than rebuilding the detector is deliberate:
    /// each `create()` costs ~3 s per landmarker on CV10 (two eyes = ~6 s,
    /// over the 3 s budget), and a fresh landmarker has no tracking history,
    /// so the right eye's CLAHE palm detector frequently fails to re-acquire
    /// mid-stream (measured on c3fix.hvrds: right eye returned nothing for
    /// the rest of the replay after a rebuild). Locking in place costs
    /// milliseconds and never loses the hand.
    void lock_variant(MediaPipeHandDetectorConfig::VariantMode mode);

private:
    struct Impl;
    explicit MediaPipeSingleViewDetector(std::unique_ptr<Impl> impl);

    std::unique_ptr<Impl> impl_;
};

}  // namespace hand_pointer
