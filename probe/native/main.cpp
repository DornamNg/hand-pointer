#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <sys/stat.h>
#include <sys/types.h>
#include <thread>
#include <vector>

#include "dataset_writer.h"
#include "cv10_metadata.h"
#include "hand_pointer/cv10_calibration_loader.h"
#include "hand_pointer/dataset_reader.h"
#include "hand_pointer/gesture_classifier.h"
#include "hand_pointer/gesture_stabilizer.h"
#include "hand_pointer/hand_backend.h"
#include "hand_pointer/hand_pairer.h"
#include "hand_pointer/one_euro_filter.h"
#include "hand_pointer/pinch_state_machine.h"
#include "hand_pointer/pointer_mapper.h"
#include "hand_pointer/stereo_unpacker.h"
#include "v4l2_source.h"
#include "preview_stream.h"
#include "udp_sink.h"

#ifdef HAND_POINTER_WITH_MEDIAPIPE
#include "hand_pointer/mediapipe_hand_backend.h"
#include "hand_pointer/variant_self_check.h"
#endif

namespace {

void usage() {
    std::cerr
        << "usage:\n"
        << "  hand-pointer-probe capture <frame-count> <output.hvrds> "
           "[device] [--preview-port=<port>]\n"
        << "  hand-pointer-probe inspect <input.hvrds>\n"
        << "  hand-pointer-probe calibration <calibration.bin>\n";
#ifdef HAND_POINTER_WITH_MEDIAPIPE
    std::cerr
        << "  hand-pointer-probe backend-smoke <model.task> "
           "<calibration.bin> <frame-count> [device]\n"
        << "  hand-pointer-probe backend-smoke <model.task> "
           "<calibration.bin> --replay <input.hvrds>\n"
        << "  (trailing switches: --cpu, --dump-rejects=<dir>, --dump-limit=<n>,\n"
           "   --no-clahe, --clahe-only, --per-eye-variant, --fixed-per-eye,\n"
           "   --self-check, --with-raw, --swap-eyes,\n"
           "   --roi-retry,\n"
        << "   --max-reproj-px=<px>, --max-missing-ms=<ms>," <<
           " --min-missing-frames=<n>,\n"
        << "   --release-confirm=<n>, --median-window=<n>,\n"
        << "   --side-gate=<any|geometry|strict|lenient|off>,\n"
        << "   --no-live-stream, --no-reconnect,\n"
        << "   --no-ratio-gate, --single-ratio-gate, --enter-ratio=<r>,\n"
        << "   --release-ratio=<r>, --enter-ratio-3d=<r>, --release-ratio-3d=<r>,\n"
        << "   --stale-ms=<ms>, --udp=<host:port>)\n";
#endif
}

// Kept identical to tools/hand_tracking/capture.py: the C++ and Python paths
// have to agree on which frames count, or a replay diff compares apples to
// oranges.
constexpr std::uint16_t kBrightExposureUs = 500;

/// Percentile over a copy (small vectors); 0 when empty.
double pct_ms(std::vector<double> values, double p) {
    if (values.empty()) return 0.0;
    std::sort(values.begin(), values.end());
    const auto idx = static_cast<std::size_t>(
        p * static_cast<double>(values.size() - 1) + 0.5);
    return values[std::min(idx, values.size() - 1)];
}
/// A backwards jump in the device clock larger than this is a reset or a bad
/// metadata frame, not a stalled stream. A stall repeats the timestamp exactly;
/// anything that moves backwards by more than a second cannot be a stall.
///
/// This exists because one bad frame killed whole runs. Its metadata carried a
/// device timestamp of 1.158e18 ns -- 36.7 years -- which became the anchor, so
/// every following healthy frame (1.29e12 ns) compared smaller and the run died
/// with "the device stopped advancing its clock" while `kernel_seq` and
/// `frame_number` were advancing normally. Seen on 1 capture in 5, never in the
/// independent V4L2 client that does not parse metadata at all.
constexpr std::int64_t kClockResetThresholdNs = 1'000'000'000;
constexpr int kReplayPrerollFrames = 10;
/// P1-9 startup variant self-check window: at most this many frames, and never
/// longer than this wall-clock budget from loop start. The frame count is the
/// spec's suggestion (30 frames ~ 2 s at 15 Hz); the wall-clock cap keeps the
/// whole decision (window + detector rebuild) under the 3 s acceptance even
/// when the kBoth probe runs at the slower 4-inference rate (~9 Hz), where 30
/// frames alone would take 3.4 s.
constexpr int kSelfCheckFrames = 30;
constexpr std::chrono::milliseconds kSelfCheckMaxWindow{2000};
/// Largest gap a healthy stream can have between two captured frames. The dark
/// (121 us) frames interleave at the illuminator cadence, so anything past a
/// few seconds is not a slow frame -- it is a stream that stopped and handed
/// back a stale or reinitialised clock.
constexpr std::int64_t kMaxFrameGapNs = 5'000'000'000;
/// Default for how long a stalled stream is given to come back by itself
/// before the device is torn down and reopened. See
/// `SmokeOptions::stale_tolerance_ms` for why this is 1 s and not the 4 s that
/// the Windows reference implementation uses.
constexpr std::chrono::milliseconds kStaleTolerance{1000};
/// Virtual gap stitched across a reopen: one bright-frame interval at 15 Hz.
/// The device clock restarts from an unrelated value after `close()`/`open()`,
/// so the outage has to be rewritten as something the state machine already
/// knows how to coast over -- see the bridge in the live loop.
constexpr std::int64_t kBridgeGapNs = 66'000'000;

/// Keeps the UVC queue drained while the processing thread is busy inferring.
///
/// Why this exists: the live loop used to capture one frame and then spend
/// ~100 ms inside four `DetectAsync` round-trips. During that stall nobody
/// called `DQBUF`, the mmap ring filled, and the isochronous stream died --
/// five times in one session the clock came back with a ~1e17 ns jump and the
/// frame metadata turned to junk. Capturing "faster" cannot fix that, because
/// the drain has to happen *while* inference runs. So a reader thread dequeues
/// continuously and publishes only the newest frame; the processing loop always
/// takes the freshest image instead of working through a backlog.
class LatestFramePump {
public:
    LatestFramePump() = default;
    ~LatestFramePump() { stop(); }

    LatestFramePump(const LatestFramePump&) = delete;
    LatestFramePump& operator=(const LatestFramePump&) = delete;

    bool start(hand_pointer::V4L2Source* source) {
        source_ = source;
        {
            // A previous run may have stopped with an error latched; without
            // clearing it a restarted pump would report a failure that has
            // already been repaired.
            std::lock_guard<std::mutex> lock(mutex_);
            error_.clear();
            running_ = true;
        }
        reader_ = std::thread([this] { read_loop(); });
        return true;
    }

    void stop() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            running_ = false;
        }
        wake_.notify_all();
        // Join unconditionally. Doubly so after an error: the reader clears
        // running_ itself before returning, and an early return here would
        // leave a joinable std::thread in the destructor, which terminates the
        // process instead of reporting the capture failure.
        if (reader_.joinable()) {
            reader_.join();
        }
    }

    /// Blocks until a frame newer than the previous take() arrives, and hands
    /// over the published buffer itself rather than a copy of it.
    ///
    /// This is a borrow: the caller may read the frame, must not write it, and
    /// must pass it back with recycle() once done. Copying instead cost an
    /// extra 615 KB memcpy per bright frame, which at 8-9 Hz of processing was
    /// worth 1.5 Hz of throughput -- more than the pump itself cost.
    ///
    /// Returns false only when the pump has stopped -- either a capture error
    /// (reported through `error`) or an explicit stop().
    bool take(std::shared_ptr<hand_pointer::CapturedFrame>* out,
              std::string* error) {
        std::unique_lock<std::mutex> lock(mutex_);
        wake_.wait(lock, [this] {
            return !running_ || generation_ != consumed_;
        });
        if (!error_.empty()) {
            if (error != nullptr) {
                *error = error_;
            }
            return false;
        }
        if (generation_ == consumed_) {
            if (error != nullptr) {
                *error = "camera frame pump stopped";
            }
            return false;
        }
        consumed_ = generation_;
        // Move it out rather than share it: with pending_ still holding the
        // same buffer, a recycled copy could be handed straight back to the
        // reader as a capture target while pending_ aliased it.
        *out = std::move(pending_);
        return true;
    }

    /// Returns a borrowed frame to the pool so the reader can capture into it
    /// again. Safe to skip -- the buffer is simply freed -- but every skipped
    /// recycle is one 615 KB allocation later.
    void recycle(std::shared_ptr<hand_pointer::CapturedFrame> frame) {
        if (!frame) {
            return;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        pool_.push_back(std::move(frame));
    }

    /// Frames that arrived and were displaced before anyone consumed them.
    /// Non-zero is normal (the pump runs at the sensor cadence, the loop at the
    /// inference cadence); it says how much the loop is behind the stream.
    std::size_t overwritten() {
        std::lock_guard<std::mutex> lock(mutex_);
        return overwritten_;
    }

private:
    /// A capture target: the last buffer the consumer gave back, or a new one
    /// if the pool is empty. Steady state alternates over three buffers
    /// (one being captured, one published, one held by the consumer), so this
    /// allocates a handful of times at startup and never again.
    std::shared_ptr<hand_pointer::CapturedFrame> acquire_locked() {
        if (!pool_.empty()) {
            auto frame = std::move(pool_.back());
            pool_.pop_back();
            return frame;
        }
        return std::make_shared<hand_pointer::CapturedFrame>();
    }

    void read_loop() {
        auto frame = std::make_shared<hand_pointer::CapturedFrame>();
        for (;;) {
            {
                std::lock_guard<std::mutex> lock(mutex_);
                if (!running_) {
                    return;
                }
            }
            std::string error;
            bool timed_out = false;
            if (!source_->capture(std::chrono::milliseconds(200), frame.get(),
                                  &timed_out, &error)) {
                if (timed_out) {
                    continue;
                }
                {
                    std::lock_guard<std::mutex> lock(mutex_);
                    error_ = error;
                    running_ = false;
                }
                wake_.notify_all();
                return;
            }
            {
                std::lock_guard<std::mutex> lock(mutex_);
                if (generation_ > consumed_) {
                    ++overwritten_;
                }
                // If nobody took the previous frame it is still ours; recycle
                // it here so an idle consumer does not churn allocations.
                auto previous = std::move(pending_);
                if (previous && previous.use_count() == 1) {
                    pool_.push_back(std::move(previous));
                }
                pending_ = std::move(frame);
                ++generation_;
                frame = acquire_locked();
            }
            wake_.notify_all();
        }
    }

    hand_pointer::V4L2Source* source_ = nullptr;
    std::thread reader_;
    std::mutex mutex_;
    std::condition_variable wake_;
    std::shared_ptr<hand_pointer::CapturedFrame> pending_;
    std::vector<std::shared_ptr<hand_pointer::CapturedFrame>> pool_;
    std::string error_;
    bool running_ = false;
    std::uint64_t generation_ = 0;
    std::uint64_t consumed_ = 0;
    std::size_t overwritten_ = 0;
};

bool capture(int frame_count,
             const std::string& output_path,
             const char* device,
             int preview_port = 0) {
    hand_pointer::V4L2Source source;
    std::string error;
    if (!source.open(device, &error)) {
        std::cerr << "open failed: " << error << '\n';
        return false;
    }

    // Optional live preview while the full-rate recording runs: the camera is
    // exclusive, so without this the host can only frame the hand before the
    // capture or look at the result afterwards. The stream is best-effort and
    // non-blocking (see preview_stream.h); a preview problem never stops the
    // capture.
    hand_pointer::PreviewStream preview;
    if (preview_port > 0) {
        std::string preview_error;
        if (!preview.listen(preview_port, &preview_error)) {
            std::cerr << "preview listen on 127.0.0.1:" << preview_port
                      << " failed: " << preview_error
                      << " (capture continues without live preview)\n";
        } else {
            std::cerr << "preview stream listening on 127.0.0.1:"
                      << preview_port << '\n';
        }
    }
    std::uint64_t preview_frames = 0;

    std::ofstream output(output_path, std::ios::binary | std::ios::trunc);
    if (!output) {
        std::cerr << "cannot create " << output_path << '\n';
        return false;
    }

    hand_pointer::DatasetWriter writer(output);
    const auto started = std::chrono::steady_clock::now();
    hand_pointer::CapturedFrame captured;
    std::int64_t previous_device_timestamp = 0;
    std::uint64_t duplicate_frame_numbers = 0;
    std::uint32_t previous_frame_number = 0;
    bool have_previous_frame_number = false;
    std::uint64_t bright_frames = 0;
    std::uint64_t zero_exposure_frames = 0;
    std::uint16_t min_exposure_us = 0;
    std::uint16_t max_exposure_us = 0;
    bool have_exposure = false;
    // A wedged UVC stream keeps handing back the same buffer, so the timestamp
    // never advances and the loop below would spin forever. Two independent
    // backstops: a count of non-advancing frames and a wall-clock deadline.
    std::uint64_t stale_frames = 0;
    constexpr std::uint64_t kStaleFrameLimit = 48;
    const auto deadline =
        started + std::chrono::milliseconds(5000 + 3000LL * frame_count);

    for (int index = 0; index < frame_count;) {
        if (std::chrono::steady_clock::now() > deadline) {
            std::cerr << "capture deadline exceeded at frame " << index
                      << " of " << frame_count << '\n';
            return false;
        }
        bool timed_out = false;
        if (!source.capture(std::chrono::milliseconds(2000), &captured,
                            &timed_out, &error)) {
            if (timed_out) {
                std::cerr << "frame timeout\n";
            } else {
                std::cerr << "capture failed: " << error << '\n';
            }
            return false;
        }
        if (captured.device_timestamp_ns <= previous_device_timestamp) {
            const std::int64_t backwards =
                previous_device_timestamp - captured.device_timestamp_ns;
            if (backwards > kClockResetThresholdNs) {
                // Clock reset, or a frame whose metadata is garbage. Re-anchor
                // and drop this frame; the following ones are fine. Judging
                // this as a stall is what produced the phantom "UVC wedge".
                if (stale_frames == 0) {
                    std::cerr << "device clock jumped backwards by " << backwards
                              << " ns (kernel_seq=" << captured.kernel_sequence
                              << " frame_number=" << captured.frame_number
                              << "); re-anchoring\n";
                }
                previous_device_timestamp = captured.device_timestamp_ns;
                stale_frames = 0;
                continue;
            }
            ++stale_frames;
            // Keep the first few, and only the first few: this is the one place
            // that can tell a real wedge (driver resending a buffer) from a
            // metadata problem (driver fine, payload not updated). Without it
            // the run just says "stopped advancing" and both look identical.
            if (stale_frames <= 3) {
                std::cerr << "stale frame #" << stale_frames
                          << ": prev_device_ts=" << previous_device_timestamp
                          << " device_ts=" << captured.device_timestamp_ns
                          << " kernel_seq=" << captured.kernel_sequence
                          << " frame_number=" << captured.frame_number
                          << " exposure_us=" << captured.exposure_us
                          << " uvc_ts=" << captured.uvc_timestamp_ns << '\n';
            }
            if (stale_frames >= kStaleFrameLimit) {
                std::cerr << "the device stopped advancing its clock after "
                          << stale_frames
                          << " frames; the stream is wedged, re-enumerate the "
                             "camera\n";
                return false;
            }
            continue;
        }
        stale_frames = 0;
        if (have_previous_frame_number &&
            captured.frame_number == previous_frame_number) {
            ++duplicate_frame_numbers;
        }
        previous_frame_number = captured.frame_number;
        have_previous_frame_number = true;
        previous_device_timestamp = captured.device_timestamp_ns;

        hand_pointer::DatasetFrame frame;
        frame.frame_number = captured.frame_number;
        frame.device_timestamp_ns = captured.device_timestamp_ns;
        frame.uvc_timestamp_ns = captured.uvc_timestamp_ns;
        frame.exposure_us = captured.exposure_us;
        frame.a_frame_flag = captured.a_frame_flag;
        frame.payload = captured.payload;
        if (!writer.write(frame, &error)) {
            std::cerr << "write failed: " << error << '\n';
            return false;
        }

        if (hand_pointer::is_bright_exposure(captured.exposure_us)) {
            ++bright_frames;
            if (preview.active()) {
                preview.publish(captured.payload.data(),
                                captured.payload.size(),
                                captured.exposure_us, captured.frame_number);
                ++preview_frames;
            }
        }
        if (captured.exposure_us == 0) {
            ++zero_exposure_frames;
        }
        if (!have_exposure || captured.exposure_us < min_exposure_us) {
            min_exposure_us = captured.exposure_us;
        }
        if (!have_exposure || captured.exposure_us > max_exposure_us) {
            max_exposure_us = captured.exposure_us;
        }
        have_exposure = true;

        ++index;
        if ((index % 45) == 0) {
            const auto elapsed = std::chrono::duration<double>(
                std::chrono::steady_clock::now() - started);
            std::cout << "frames=" << index
                      << " fps=" << (index / elapsed.count())
                      << " kernel_seq=" << captured.kernel_sequence
                      << " device_frame=" << captured.frame_number
                      << " exposure_us=" << captured.exposure_us
                      << " bright=" << bright_frames << '\n';
        }
    }

    const auto elapsed = std::chrono::duration<double>(
        std::chrono::steady_clock::now() - started);
    const double bright_ratio =
        frame_count > 0
            ? static_cast<double>(bright_frames) / frame_count
            : 0.0;
    std::cout << "capture complete frames=" << frame_count
              << " elapsed_s=" << elapsed.count()
              << " duplicate_frame_numbers=" << duplicate_frame_numbers
              << " exposure_us_min=" << min_exposure_us
              << " exposure_us_max=" << max_exposure_us
              << " bright_frames=" << bright_frames
              << " bright_ratio=" << bright_ratio
              << " zero_exposure_frames=" << zero_exposure_frames
              << " preview_frames=" << preview_frames
              << " preview_dropped=" << preview.dropped()
              << " output=" << output_path << '\n';
    return true;
}

bool inspect(const std::string& input_path) {
    std::ifstream input(input_path, std::ios::binary);
    if (!input) {
        std::cerr << "cannot open " << input_path << '\n';
        return false;
    }

    hand_pointer::DatasetReader reader(input);
    hand_pointer::DatasetFrame frame;
    std::string error;
    std::uint64_t count = 0;
    std::int64_t first_timestamp = 0;
    std::int64_t previous_timestamp = 0;
    std::uint64_t duplicate_frame_numbers = 0;
    std::uint32_t previous_frame_number = 0;
    bool have_previous = false;
    std::uint64_t bright_frames = 0;
    std::uint64_t zero_exposure_frames = 0;
    std::uint16_t min_exposure_us = 0;
    std::uint16_t max_exposure_us = 0;

    while (true) {
        const auto result = reader.next(&frame, &error);
        if (result == hand_pointer::DatasetReadResult::kEnd) {
            break;
        }
        if (result == hand_pointer::DatasetReadResult::kError) {
            std::cerr << "dataset error at frame " << count << ": " << error
                      << '\n';
            return false;
        }
        if (have_previous && frame.frame_number == previous_frame_number) {
            ++duplicate_frame_numbers;
        }
        if (hand_pointer::is_bright_exposure(frame.exposure_us)) {
            ++bright_frames;
        }
        if (frame.exposure_us == 0) {
            ++zero_exposure_frames;
        }
        if (count == 0 || frame.exposure_us < min_exposure_us) {
            min_exposure_us = frame.exposure_us;
        }
        if (count == 0 || frame.exposure_us > max_exposure_us) {
            max_exposure_us = frame.exposure_us;
        }
        if (count == 0) {
            first_timestamp = frame.device_timestamp_ns;
        }
        previous_frame_number = frame.frame_number;
        previous_timestamp = frame.device_timestamp_ns;
        have_previous = true;
        ++count;
    }

    if (count == 0) {
        std::cerr << "dataset is empty\n";
        return false;
    }
    const double duration_s =
        static_cast<double>(previous_timestamp - first_timestamp) /
        1'000'000'000.0;
    const double bright_ratio =
        count > 0 ? static_cast<double>(bright_frames) / count : 0.0;
    std::cout << "frames=" << count
              << " duration_s=" << duration_s
              << " duplicate_frame_numbers=" << duplicate_frame_numbers
              << " exposure_us_min=" << min_exposure_us
              << " exposure_us_max=" << max_exposure_us
              << " bright_frames=" << bright_frames
              << " bright_ratio=" << bright_ratio
              << " zero_exposure_frames=" << zero_exposure_frames
              << '\n';
    return true;
}

bool print_calibration(const std::string& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        std::cerr << "cannot open " << path << '\n';
        return false;
    }
    const std::vector<std::uint8_t> bytes{
        std::istreambuf_iterator<char>(input),
        std::istreambuf_iterator<char>()};
    std::string error;
    const auto calibration =
        hand_pointer::parse_cv10_locator_calibration(bytes.data(),
                                                     bytes.size(), &error);
    if (!calibration.has_value()) {
        std::cerr << "calibration failed: " << error << '\n';
        return false;
    }
    std::cout << "left fx=" << calibration->left.intrinsics(0, 0)
              << " fy=" << calibration->left.intrinsics(1, 1)
              << " cx=" << calibration->left.intrinsics(0, 2)
              << " cy=" << calibration->left.intrinsics(1, 2) << '\n'
              << "right fx=" << calibration->right.intrinsics(0, 0)
              << " fy=" << calibration->right.intrinsics(1, 1)
              << " cx=" << calibration->right.intrinsics(0, 2)
              << " cy=" << calibration->right.intrinsics(1, 2) << '\n'
              << "baseline_m="
              << calibration->right_translation_m.norm() << '\n';
    return true;
}

#ifdef HAND_POINTER_WITH_MEDIAPIPE
namespace {

/// Why a frame produced no observation, in one line.
///
/// A rejected frame is the only place the pairing gates are invisible: on the
/// accepted path the observation carries the numbers, on the rejected path
/// everything is discarded. Replaying a capture and reading this is how a low
/// `both_rate` gets attributed to handedness, epipolar distance or scale
/// instead of being guessed at.
struct RejectSummary {
    bool any_combination = false;
    hand_pointer::PairDiagnosis furthest;  // deepest gate any combination hit
    std::string tally;                     // "wrong_side:1,scale_ratio:2"
};

RejectSummary summarise_rejections(
    const hand_pointer::HandPairer& pairer,
    const std::vector<hand_pointer::HandCandidate>& left,
    const std::vector<hand_pointer::HandCandidate>& right) {
    RejectSummary summary;
    constexpr std::size_t kReasonCount =
        static_cast<std::size_t>(
            hand_pointer::PairRejectReason::kTriangulationInvalid) +
        1;
    std::array<int, kReasonCount> counts{};
    for (const auto& left_candidate : left) {
        for (const auto& right_candidate : right) {
            const auto diagnosis =
                pairer.diagnose(left_candidate, right_candidate);
            if (diagnosis.reason == hand_pointer::PairRejectReason::kNone) {
                continue;  // pair_best would have accepted this combination
            }
            summary.any_combination = true;
            ++counts[static_cast<std::size_t>(diagnosis.reason)];
            if (static_cast<int>(diagnosis.reason) >
                static_cast<int>(summary.furthest.reason)) {
                summary.furthest = diagnosis;
            }
        }
    }
    for (std::size_t i = 1; i < counts.size(); ++i) {
        if (counts[i] == 0) {
            continue;
        }
        if (!summary.tally.empty()) {
            summary.tally += ',';
        }
        summary.tally += hand_pointer::pair_reject_reason_text(
            static_cast<hand_pointer::PairRejectReason>(i));
        summary.tally += ':';
        summary.tally += std::to_string(counts[i]);
    }
    return summary;
}

// Writing the plane out as a raw 640x480 blob instead of a PNG keeps the probe
// free of any encoder: the host already has numpy and can turn 300 KB of bytes
// into an image in two lines.
void dump_plane(const std::string& dir, const char* tag, std::uint64_t frame,
                const std::uint8_t* data, std::size_t bytes) {
    char path[512];
    std::snprintf(path, sizeof(path), "%s/%s_%08llu.gray", dir.c_str(), tag,
                  static_cast<unsigned long long>(frame));
    std::ofstream out(path, std::ios::binary);
    if (!out) {
        std::cerr << "cannot write " << path << '\n';
        return;
    }
    out.write(reinterpret_cast<const char*>(data),
              static_cast<std::streamsize>(bytes));
}

const char* side_text(hand_pointer::HandSide side) {
    return side == hand_pointer::HandSide::kRight ? "R" : "L";
}

/// The wire format, in one place. See udp_sink.h for the field list; the
/// receiver parses positionally, so appending a field is safe and inserting
/// one is not.
void publish_pointer(hand_pointer::UdpSink* sink, std::uint32_t sequence,
                     const hand_pointer::PointerSample& sample, bool pinched,
                     double gap_mm, double palm_mm,
                     const hand_pointer::HandObservation& observation,
                     int gesture_raw_code, int gesture_stable_code,
                     const Eigen::Vector3d& palm_center, bool has_palm_center) {
    if (sink == nullptr || !sink->enabled()) {
        return;
    }
    int flags = 0;
    if (sample.tracked) { flags |= 1; }
    if (sample.select_pressed) { flags |= 2; }
    if (sample.select_released) { flags |= 4; }
    if (pinched) { flags |= 8; }
    // 1024 bytes: the 21 landmarks appended below take ~63 x 9 bytes on top of
    // the ~120 byte header, well under the ~1472 byte UDP payload limit.
    char buffer[1024];
    int length = std::snprintf(
        buffer, sizeof(buffer),
        "HVPP1 %u %lld %d %.4f %.4f %.4f %.4f %.4f %.4f %.1f %.1f",
        sequence, static_cast<long long>(sample.timestamp_ns), flags,
        sample.aim_forward.x(), sample.aim_forward.y(), sample.aim_forward.z(),
        sample.aim_origin_m.x(), sample.aim_origin_m.y(),
        sample.aim_origin_m.z(), gap_mm, palm_mm);
    if (length <= 0) {
        return;
    }
    // 21 landmarks, 3 floats each, left-camera frame metres (x right, y down,
    // z forward) -- the same frame as the aim/origin above. Unmeasured points
    // are sent as 0 0 0 so a consumer can tell them apart from real geometry.
    if (length < static_cast<int>(sizeof(buffer))) {
        for (std::size_t i = 0; i < hand_pointer::kHandLandmarkCount; ++i) {
            double x = 0.0, y = 0.0, z = 0.0;
            if (observation.landmark_measured[i]) {
                const auto& p = observation.landmarks_m[i].position_m;
                x = p.x();
                y = p.y();
                z = p.z();
            }
            const int written = std::snprintf(buffer + length,
                                              sizeof(buffer) - length,
                                              " %.4f %.4f %.4f", x, y, z);
            if (written <= 0 ||
                length + written >= static_cast<int>(sizeof(buffer))) {
                length = static_cast<int>(sizeof(buffer)) - 1;
                break;
            }
            length += written;
        }
    }
    // Two gesture codes after the landmarks (indices 75 and 76): the raw
    // per-frame rule classification and the stabilised one. Consumers that do
    // not know them ignore the trailing tokens; the landmark start index is
    // unchanged.
    //
    // The filtered palm centre follows (indices 77-79, metres, same frame):
    // the hand's mirror-symmetric point, which the 2D cursor maps instead of
    // the index fingertip (the fingertip sits on the thumb side, so a centred
    // left hand put the square slightly right of centre). Unmeasured is sent
    // as 0 0 0 so a consumer can fall back to the fingertip ray.
    if (length < static_cast<int>(sizeof(buffer))) {
        const int written = std::snprintf(
            buffer + length, sizeof(buffer) - length,
            " %d %d %.4f %.4f %.4f", gesture_raw_code,
            gesture_stable_code, has_palm_center ? palm_center.x() : 0.0,
            has_palm_center ? palm_center.y() : 0.0,
            has_palm_center ? palm_center.z() : 0.0);
        // The trailing fields only go out when they fit whole: sending the old
        // length (as this did before) silently dropped them, and a truncated
        // packet is worse than one an older receiver still understands.
        if (written > 0 &&
            length + written < static_cast<int>(sizeof(buffer))) {
            length += written;
        }
    }
    sink->send(buffer, static_cast<std::size_t>(length));
}

/// Same packet with the tracked bit clear. The aim vector is repeated rather
/// than zeroed so a receiver can still show "last seen here" while it decides
/// how long to coast.
void publish_missing(hand_pointer::UdpSink* sink, std::uint32_t sequence,
                     std::int64_t timestamp_ns, bool pinched,
                     const hand_pointer::PinchEvent& event) {
    if (sink == nullptr || !sink->enabled()) {
        return;
    }
    int flags = 0;
    if (event.released) { flags |= 4; }
    if (pinched) { flags |= 8; }
    char buffer[256];
    const int length = std::snprintf(buffer, sizeof(buffer),
                                     "HVPP1 %u %lld %d", sequence,
                                     static_cast<long long>(timestamp_ns), flags);
    if (length > 0) {
        sink->send(buffer, static_cast<std::size_t>(length));
    }
}

const char* landmark_text(hand_pointer::HandLandmarkIndex index) {
    switch (index) {
        case hand_pointer::HandLandmarkIndex::kWrist:
            return "wrist";
        case hand_pointer::HandLandmarkIndex::kIndexTip:
            return "index_tip";
        case hand_pointer::HandLandmarkIndex::kThumbTip:
            return "thumb_tip";
        case hand_pointer::HandLandmarkIndex::kIndexMcp:
            return "index_mcp";
        case hand_pointer::HandLandmarkIndex::kMiddleMcp:
            return "middle_mcp";
        case hand_pointer::HandLandmarkIndex::kPinkyMcp:
            return "pinky_mcp";
    }
    return "unknown";
}

}  // namespace

/// Which image variant(s) each eye runs, and how that is chosen.
enum class VariantStrategy {
    /// P1-9 (default): run both variants on both eyes for a short startup
    /// window, then rebuild each eye's detector with the variant that actually
    /// produced candidates there. Falls back to kBoth when the window cannot
    /// decide.
    kSelfCheck,
    /// Legacy hardcoded per-eye split (left raw, right CLAHE). Kept for replay
    /// A/B against the pre-P1-9 numbers.
    kFixedPerEye,
    /// Both variants on both eyes, always -- the pre-2026-12-14 baseline.
    kBoth,
    /// Raw image only on both eyes.
    kRawOnly,
    /// CLAHE image only on both eyes.
    kClaheOnly,
};

/// Everything a smoke run can be tuned with.
///
/// These were positional parameters until there were five of them, at which
/// point a call site reading `backend_smoke(a, b, n, dev, {}, true, 12.0, 3,
/// kStrict)` stopped being readable. A struct also lets the next knob be added
/// without editing either call.
struct SmokeOptions {
    VariantStrategy variant_strategy = VariantStrategy::kSelfCheck;
    /// Test aid for P1-9 acceptance #2: swap the two image planes before
    /// detection, simulating a unit whose eyes want the opposite assignment.
    /// The self-check should lock the opposite split (left CLAHE, right raw);
    /// stereo pairing will not work because the calibration no longer matches.
    bool swap_eyes = false;
    /// Live-stream (`DetectAsync`) rather than one blocking `DetectForVideo`
    /// per frame. Kept switchable so the same recording can show that the
    /// pixels, not just the hit rate, are unchanged.
    bool live_stream = true;
    /// GPU delegate. Off (`--cpu`) restores the 7 Hz baseline for the A/B.
    bool use_gpu = true;
    /// When set (`--dump-rejects=<dir>`), the two image planes of a frame the
    /// pairer could not use are written out, up to `dump_limit` frames.
    ///
    /// "It only works with the palm facing up" is a statement about pixels, and
    /// the pixels are the only way to tell a detector miss from a hand that was
    /// simply not where the camera was looking. A recording cannot answer it,
    /// because it cannot be reproduced on demand.
    std::string dump_dir;
    int dump_limit = 40;
    double max_reprojection_px = 12.0;
    double max_missing_ms = 450.0;
    int min_missing_frames = 1;
    int release_confirm_frames = 2;
    /// Samples in the gap median window. Three is the shipped cut: it halves
    /// the press/release latency of the five-frame baseline without changing a
    /// single event on the replays (see §9.9.5). Kept switchable so the noisy
    /// captures can re-open the question instead of re-arguing it.
    int median_window = 3;
    hand_pointer::SidePolicy side_policy = hand_pointer::SidePolicy::kAny;
    /// Palm-detector confidence floor. hand8's right eye loses a fully visible,
    /// flat open palm for 72 consecutive frames at the 0.5 default and picks it
    /// up again the moment the hand rotates -- so this is the knob that decides
    /// whether that is a threshold problem or an image problem.
    float min_detect_confidence = 0.5F;
    /// Zoom retry: when one eye reports no hand but saw one recently, re-run the
    /// palm detector on a 320x320 crop around the last position. Off restores
    /// the exact pre-change behaviour for an A/B on a fixed capture.
    bool use_roi_retry = false;
    /// Reopen the device when the stream wedges.
    ///
    /// On by default for the live path only, because that is the only path long
    /// enough to hit it: a 12.5 s capture survives ~65% of the time, so a
    /// two-minute trial meets several wedges and would otherwise end at the
    /// first one. Replay never touches a device and is unaffected.
    bool reconnect = true;
    /// How long a stalled stream gets before the device is torn down.
    ///
    /// The 4 s this used to be came from HwVRGlassLite, whose Windows driver
    /// (usbvideo.sys) resubmits the URB itself and therefore often recovers
    /// unaided. uvcvideo does not: once `usb_submit_urb` returns -EPERM it
    /// drops the URB chain for good, so waiting is pure dead time. Measured on
    /// this device, the reopen costs ~4.6 s of no output and the stream wedges
    /// every 15-20 s, i.e. 20% of a run was spent waiting for a recovery that
    /// cannot happen. The switch exists so the two values can be A/B'd.
    int stale_tolerance_ms = 1000;
    /// Gate the pinch on gap/palm_length. See PinchConfig::use_ratio_gate: the
    /// detector's palm length carries an 8.8% capture-to-capture bias, so a
    /// fixed millimetre gate is a different physical gap on every capture.
    /// `--no-ratio-gate` restores the absolute 45/55 mm gate for the A/B.
    bool use_ratio_gate = true;
    /// Image-plane (x,y) ratio thresholds for the dual-ratio gate.
    double enter_ratio = 0.465;
    double release_ratio = 0.565;
    /// 3D ratio thresholds for the dual gate; `--single-ratio-gate` restores
    /// the pre-2026-12-23 single 3D gate using enter_ratio/release_ratio.
    bool use_dual_ratio_gate = true;
    double enter_ratio_3d = 0.56;
    double release_ratio_3d = 0.66;
    /// "host:port" to broadcast one text datagram per processed frame. Empty
    /// keeps the probe a pure transcript reader.
    std::string udp_target;
    /// When > 0, `capture` also serves the downscaled live preview on this
    /// loopback TCP port (reached from the host through `adb forward`).
    int preview_port = 0;
};

bool backend_smoke(const std::string& model_path,
                   const std::string& calibration_path,
                   int frame_count,
                   const char* device,
                   const std::string& replay_path,
                   const SmokeOptions& options) {
    std::ifstream calibration_file(calibration_path, std::ios::binary);
    if (!calibration_file) {
        std::cerr << "cannot open " << calibration_path << '\n';
        return false;
    }
    const std::vector<std::uint8_t> calibration_bytes{
        std::istreambuf_iterator<char>(calibration_file),
        std::istreambuf_iterator<char>()};
    std::string error;
    const auto calibration = hand_pointer::parse_cv10_locator_calibration(
        calibration_bytes.data(), calibration_bytes.size(), &error);
    if (!calibration.has_value()) {
        std::cerr << "calibration failed: " << error << '\n';
        return false;
    }

    std::ifstream replay_input;
    std::unique_ptr<hand_pointer::DatasetReader> replay_reader;
    if (!replay_path.empty()) {
        replay_input.open(replay_path, std::ios::binary);
        if (!replay_input) {
            std::cerr << "cannot open " << replay_path << '\n';
            return false;
        }
        replay_reader =
            std::make_unique<hand_pointer::DatasetReader>(replay_input);
    }
    const bool replaying = replay_reader != nullptr;

    // The sink is optional and failure to open it is fatal: a run that was
    // asked to publish and silently does not is worse than one that refuses to
    // start, because the receiver just sits there looking healthy.
    std::unique_ptr<hand_pointer::UdpSink> udp;
    std::uint32_t udp_sequence = 0;
    if (!options.udp_target.empty()) {
        const auto colon = options.udp_target.rfind(':');
        if (colon == std::string::npos) {
            std::cerr << "--udp needs host:port, got " << options.udp_target
                      << '\n';
            return false;
        }
        const std::string host = options.udp_target.substr(0, colon);
        const int port = std::atoi(options.udp_target.c_str() + colon + 1);
        std::string sink_error;
        udp = std::make_unique<hand_pointer::UdpSink>();
        if (port <= 0 || port > 65535 || !udp->open(host, port, &sink_error)) {
            std::cerr << "udp sink failed: "
                      << (port <= 0 || port > 65535 ? "bad port" : sink_error)
                      << '\n';
            return false;
        }
        std::cout << "udp sink -> " << host << ':' << port << '\n';
    }

    hand_pointer::MediaPipeHandDetectorConfig detector_config;
    detector_config.model_path = model_path;
    detector_config.swap_handedness = false;
    using VariantMode = hand_pointer::MediaPipeHandDetectorConfig::VariantMode;
    VariantMode left_variant = VariantMode::kBoth;
    VariantMode right_variant = VariantMode::kBoth;
    switch (options.variant_strategy) {
        case VariantStrategy::kSelfCheck:
            // P1-9: both variants on both eyes during the probe window; the
            // detectors are rebuilt with the per-eye winners once it finishes.
            left_variant = right_variant = VariantMode::kBoth;
            break;
        case VariantStrategy::kFixedPerEye:
            // Verified empirically on c3fix.hvrds. Either variant on both eyes
            // gives accepted=0, this split gives 30/30, and the opposite split
            // also gives 0 -- so the pairing is not interchangeable. The eye
            // that carries the hand in the raw image is `image.left` despite
            // the two eyes' brightness ordering; see `VariantMode`.
            left_variant = VariantMode::kRawOnly;
            right_variant = VariantMode::kClaheOnly;
            break;
        case VariantStrategy::kBoth:
            left_variant = right_variant = VariantMode::kBoth;
            break;
        case VariantStrategy::kRawOnly:
            left_variant = right_variant = VariantMode::kRawOnly;
            break;
        case VariantStrategy::kClaheOnly:
            left_variant = right_variant = VariantMode::kClaheOnly;
            break;
    }
    detector_config.variant_mode = left_variant;
    detector_config.use_live_stream = options.live_stream;
    detector_config.use_gpu = options.use_gpu;
    // Only the palm-detector gate. Touching min_hand_presence_confidence too
    // moved hand7's landmarks by millimetres on frames that were already
    // accepted -- two thresholds bundled into one flag makes an A/B
    // unattributable, so presence stays at its default.
    detector_config.min_hand_detection_confidence =
        options.min_detect_confidence;
    detector_config.use_roi_retry = options.use_roi_retry;
    // Each eye gets its own copy: the variant choice is per eye, and `create`
    // takes the mode from the config it is handed.
    auto left_config = detector_config;
    left_config.variant_mode = left_variant;
    auto right_config = detector_config;
    right_config.variant_mode = right_variant;
    auto left =
        hand_pointer::MediaPipeSingleViewDetector::create(left_config, &error);
    if (!left) {
        std::cerr << "left detector failed: " << error << '\n';
        return false;
    }
    auto right =
        hand_pointer::MediaPipeSingleViewDetector::create(right_config, &error);
    if (!right) {
        std::cerr << "right detector failed: " << error << '\n';
        return false;
    }

    // The retry counters and the P1-9 lock live on the concrete detector,
    // which the backend is about to own; these raw pointers stay valid for as
    // long as it does.
    hand_pointer::MediaPipeSingleViewDetector* left_stats = left.get();
    hand_pointer::MediaPipeSingleViewDetector* right_stats = right.get();
    auto backend = std::make_unique<hand_pointer::StereoHandBackend>(
        std::move(left), std::move(right));
    // The CV10 locator is a fisheye pair, not a rectilinear one: with the radtan
    // model the reconstructed hand sits 400mm away from where it is, which the
    // millimetre pinch thresholds cannot survive.
    hand_pointer::HandPairerConfig pairer_config;
    pairer_config.side_policy = options.side_policy;
    hand_pointer::HandPairer pairer(
        hand_pointer::StereoTriangulator(
            *calibration, hand_pointer::StereoCameraModel::kFisheyeKb4,
            options.max_reprojection_px),
        pairer_config);
    hand_pointer::OneEuroFilter3 wrist_filter;
    hand_pointer::OneEuroFilter3 index_filter;
    hand_pointer::OneEuroFilter3 thumb_filter;
    hand_pointer::OneEuroFilter3 palm_filter;
    hand_pointer::PinchConfig pinch_config;
    pinch_config.max_missing_ms = options.max_missing_ms;
    pinch_config.min_missing_frames = options.min_missing_frames;
    pinch_config.release_confirm_frames = options.release_confirm_frames;
    pinch_config.median_window = options.median_window;
    pinch_config.use_ratio_gate = options.use_ratio_gate;
    pinch_config.enter_ratio = options.enter_ratio;
    pinch_config.release_ratio = options.release_ratio;
    pinch_config.use_dual_ratio_gate = options.use_dual_ratio_gate;
    pinch_config.enter_ratio_3d = options.enter_ratio_3d;
    pinch_config.release_ratio_3d = options.release_ratio_3d;
    hand_pointer::PinchStateMachine pinch(pinch_config);
    hand_pointer::PointerMapper pointer;
    hand_pointer::V4L2Source source;
    if (!replaying && !source.open(device, &error)) {
        std::cerr << "open camera failed: " << error << '\n';
        return false;
    }

    // Started after open() and before the first capture: from here on the
    // reader thread owns DQBUF, so the processing loop may spend as long as it
    // needs in inference without starving the stream.
    LatestFramePump pump;
    if (!replaying) {
        pump.start(&source);
    }

    hand_pointer::CapturedFrame captured;
    /// The live path borrows the pump's buffer instead of copying into
    /// `captured`; `view` below is the one place that difference is hidden.
    std::shared_ptr<hand_pointer::CapturedFrame> live_frame;
    int processed = 0;
    int accepted = 0;
    // Sum of measured landmarks over accepted frames, for the 21-point summary.
    long long landmarks_measured_total = 0;
    int bright_index = -1;
    int presses = 0;
    int releases = 0;
    int dumped_frames = 0;
    if (!options.dump_dir.empty()) {
        ::mkdir(options.dump_dir.c_str(), 0775);
        std::cout << "dump rejects -> " << options.dump_dir << " (limit "
                  << options.dump_limit << " frames)\n";
    }
    std::vector<double> ray_gaps;
    std::vector<double> chiralities;
    // Per-gesture frame counts, indexed by static_cast<int>(HandGesture).
    std::array<int, 8> gesture_counts{};
    // Same tally after GestureStabilizer, plus switch counts raw vs stable so
    // a recording can show how much flicker the smoothing removed.
    std::array<int, 8> gesture_stable_counts{};
    hand_pointer::GestureStabilizer gesture_stabilizer;
    int gesture_raw_switches = 0;
    int gesture_stable_switches = 0;
    // Both start at kNone, so the first confirmation counts as a switch for
    // raw and stable alike and the two numbers stay comparable.
    hand_pointer::HandGesture last_raw_gesture = hand_pointer::HandGesture::kNone;
    hand_pointer::HandGesture last_stable_gesture =
        hand_pointer::HandGesture::kNone;
    int left_side_frames = 0;
    int side_conflicts = 0;
    std::int64_t previous_processed_timestamp_ns = 0;
    const auto stale_tolerance =
        std::chrono::milliseconds(options.stale_tolerance_ms);
    /// Device clock as read straight off the last frame, bright or dark. The
    /// wedge test runs on this one, because it is the value the driver stops
    /// advancing; everything downstream runs on `virtual`, which survives a
    /// reopen (see `timestamp_offset_ns`).
    std::int64_t previous_raw_timestamp_ns = 0;
    /// virtual = raw + offset. Zero until a reconnect shifts it, so replay and
    /// any run with no wedge behave exactly as before.
    std::int64_t timestamp_offset_ns = 0;
    /// Virtual timestamp the reopened stream has to continue from, or -1 when
    /// there is nothing to continue.
    std::int64_t bridge_from_ns = -1;
    std::int64_t last_virtual_timestamp_ns = 0;
    std::uint64_t stale_frames = 0;
    int reconnects = 0;
    auto last_advance = std::chrono::steady_clock::now();

    /// Rebuilds the transfer ring. This is the only repair available from user
    /// space: uvcvideo gives up resubmitting a bulk URB (`Failed to resubmit
    /// video URB (-1)`, i.e. -EPERM, the endpoint is gone) and never retries,
    /// so the stream cannot recover by itself once the ring is torn. STREAMOFF
    /// plus a fresh REQBUFS and STREAMON puts it back.
    const auto reconnect = [&]() {
        // Bound the retries: a module that wedges again straight after every
        // reopen would otherwise loop for as long as the run lasts, 4 s at a
        // time, and never report anything. Past this many, the device is in the
        // state only a power cycle clears.
        if (reconnects >= 10) {
            std::cerr << "camera wedged again after " << reconnects
                      << " reconnects; only a power cycle on the UVC branch "
                         "clears this\n";
            return false;
        }
        pump.recycle(std::move(live_frame));
        pump.stop();
        source.close();
        // Three tries. The first reopen almost always lands; when it does not,
        // the device usually needs another moment to finish tearing down.
        bool reopened = false;
        for (int attempt = 0; attempt < 3 && !reopened; ++attempt) {
            if (attempt > 0) {
                std::this_thread::sleep_for(std::chrono::milliseconds(200));
            }
            reopened = source.open(device, &error);
        }
        if (!reopened) {
            return false;
        }
        pump.start(&source);
        ++reconnects;
        // Stitch the outage to the outgoing timeline as one frame interval.
        // Without this the state machine sees the ~600 ms hole, exceeds
        // max_missing_ms, drops `armed_`, and silently eats the next pinch --
        // which on a live trial is indistinguishable from a real miss.
        bridge_from_ns =
            last_virtual_timestamp_ns != 0 ? last_virtual_timestamp_ns : -1;
        previous_raw_timestamp_ns = 0;
        previous_processed_timestamp_ns = 0;
        stale_frames = 0;
        last_advance = std::chrono::steady_clock::now();
        std::cerr << "camera reopened after a wedge (reconnect #" << reconnects
                  << ")\n";
        return true;
    };

    // --- P1-9 startup variant self-check state ---
    const auto variant_mode_name = [](VariantMode mode) -> const char* {
        switch (mode) {
            case VariantMode::kBoth:
                return "both";
            case VariantMode::kClaheOnly:
                return "clahe";
            case VariantMode::kRawOnly:
                return "raw";
        }
        return "both";
    };
    const bool self_check_configured =
        options.variant_strategy == VariantStrategy::kSelfCheck;
    hand_pointer::VariantTrialStats left_trial;
    hand_pointer::VariantTrialStats right_trial;
    bool self_check_active = self_check_configured;
    int self_check_frames = 0;
    std::string self_check_status =
        self_check_configured ? "pending" : "disabled";
    // When the lock landed, and how many frames had been counted then, so the
    // summary can report the frame rate *after* the probe window separately
    // from the startup average (which includes the slow kBoth window).
    bool have_lock_time = false;
    std::chrono::steady_clock::time_point locked_at{};
    int processed_at_lock = 0;

    // Lightweight on-device compute timing: wall time spent inside
    // backend->process() per bright frame (all frames and post-lock steady
    // state). Printed on the summary line; does not affect the pipeline.
    std::vector<double> proc_ms;
    std::vector<double> proc_ms_locked;
    const auto started = std::chrono::steady_clock::now();
    while (processed < frame_count) {
        /// What this iteration will score. Replay fills `captured` from the
        /// dataset; the live path points at the pump's borrowed buffer.
        const hand_pointer::CapturedFrame* view = nullptr;
        /// Timestamp every consumer below uses. It equals the device clock
        /// except across a reconnect, where it continues the pre-wedge
        /// timeline so a 600 ms outage does not look like a 600 ms dropout.
        std::int64_t frame_ts_ns = 0;
        if (replaying) {
            hand_pointer::DatasetFrame frame;
            std::string read_error;
            const auto result = replay_reader->next(&frame, &read_error);
            if (result == hand_pointer::DatasetReadResult::kEnd) {
                break;
            }
            if (result == hand_pointer::DatasetReadResult::kError) {
                std::cerr << "dataset error: " << read_error << '\n';
                return false;
            }
            captured.payload = frame.payload;
            captured.device_timestamp_ns = frame.device_timestamp_ns;
            captured.uvc_timestamp_ns = frame.uvc_timestamp_ns;
            captured.frame_number =
                static_cast<std::uint32_t>(frame.frame_number);
            captured.exposure_us = frame.exposure_us;
            captured.a_frame_flag = frame.a_frame_flag;
            view = &captured;
            frame_ts_ns = frame.device_timestamp_ns;
            // The reference pipeline only consumes bright frames; the dark ones
            // are illuminator flashes and carry no hand.
            if (frame.exposure_us <= kBrightExposureUs) {
                continue;
            }
        } else {
            // Hand the previous frame back before borrowing the next one, so
            // the reader always has a free buffer to capture into. The borrow
            // ends when `view` goes out of scope at the bottom of this
            // iteration, which is why the recycle has to happen here and not
            // after the guards below (they `continue`).
            pump.recycle(std::move(live_frame));
            // The pump owns DQBUF now; this just hands over the newest frame it
            // has seen. Dark frames and the 60 ms pacing gate are still decided
            // here, on the frame that arrives, exactly as before.
            if (!pump.take(&live_frame, &error)) {
                // The reader thread stops only on a capture error, which is the
                // other face of the same wedge, so it gets the same repair.
                if (options.reconnect && reconnect()) {
                    continue;
                }
                std::cerr << "camera capture failed: " << error << '\n';
                return false;
            }
            view = live_frame.get();
            const std::int64_t raw_timestamp_ns = view->device_timestamp_ns;

            // A wedged UVC stream does not fail the read. It hands back the
            // same buffer forever: the device clock stops advancing while every
            // other field (frame number, exposure) still looks plausible, which
            // is why an unguarded loop once scored 58 garbage frames as "no
            // hand" and made a driver fault look like a detection failure.
            bool reanchored = false;
            if (bridge_from_ns >= 0 && raw_timestamp_ns != 0) {
                // First frame after a reopen: the device clock restarted from
                // an unrelated value, so continue the old timeline instead of
                // comparing against it.
                timestamp_offset_ns =
                    bridge_from_ns + kBridgeGapNs - raw_timestamp_ns;
                bridge_from_ns = -1;
                reanchored = true;
            }
            frame_ts_ns = raw_timestamp_ns + timestamp_offset_ns;
            if (!reanchored && previous_raw_timestamp_ns != 0 &&
                raw_timestamp_ns != 0) {
                const std::int64_t delta =
                    raw_timestamp_ns - previous_raw_timestamp_ns;
                if (delta < 0 && -delta > kClockResetThresholdNs) {
                    // Same bad-frame case as the capture path: one frame with a
                    // 1e18 ns timestamp used to become the anchor and make every
                    // later frame look stalled, tearing down a healthy device
                    // over and over. Re-anchor instead of repairing what is not
                    // broken.
                    previous_raw_timestamp_ns = raw_timestamp_ns;
                    stale_frames = 0;
                    continue;
                }
                if (delta <= 0) {
                    // Give the driver a chance to recover by itself before
                    // tearing the device down. Burning the CPU while wedged is
                    // useless -- DQBUF returns the stale buffer immediately --
                    // so the wait is a sleep, not a spin.
                    ++stale_frames;
                    const auto stalled_for =
                        std::chrono::steady_clock::now() - last_advance;
                    if (stalled_for < stale_tolerance) {
                        std::this_thread::sleep_for(
                            std::chrono::milliseconds(2));
                        continue;
                    }
                    if (!options.reconnect || !reconnect()) {
                        std::cerr
                            << "camera stream wedged: the device clock did not "
                               "advance for "
                            << std::chrono::duration_cast<std::chrono::milliseconds>(
                                   stalled_for)
                                   .count()
                            << " ms over " << stale_frames
                            << " frames and reopening the device did not help\n";
                        return false;
                    }
                    continue;
                }
                if (delta > kMaxFrameGapNs) {
                    // The clock restarted under us (the device dropped off the
                    // bus and came back). Same repair, different symptom.
                    if (!options.reconnect || !reconnect()) {
                        std::cerr << "camera stream corrupted: device timestamp "
                                     "jumped by "
                                  << delta << " ns after " << processed
                                  << " processed frames\n";
                        return false;
                    }
                    continue;
                }
            }
            if (raw_timestamp_ns != 0) {
                previous_raw_timestamp_ns = raw_timestamp_ns;
                last_advance = std::chrono::steady_clock::now();
                stale_frames = 0;
            }
            last_virtual_timestamp_ns = frame_ts_ns;
            // Same rule as the replay path above and as the reference
            // pipeline: the 121 us frames are under-exposed artefacts, not hand
            // images. Scoring them here would cap both_rate at the 1-in-3 bright
            // cadence no matter how well the hand is framed, and spend two
            // thirds of the inference budget on frames nothing can be found in.
            if (view->exposure_us <= kBrightExposureUs) {
                continue;
            }
            if (previous_processed_timestamp_ns != 0 &&
                frame_ts_ns - previous_processed_timestamp_ns < 60'000'000) {
                continue;
            }
            previous_processed_timestamp_ns = frame_ts_ns;
        }
        ++bright_index;
        // Preroll, not skip: the first bright frames are still converging, so
        // the detector has to see them, but nothing downstream may consume the
        // result. Cutting them out of the sequence loses the tracker lock.
        const bool preroll = replaying && bright_index < kReplayPrerollFrames;

        const auto unpacked = hand_pointer::StereoUnpacker::unpack(
            hand_pointer::RawStereoFrame{
                view->payload.data(), view->payload.size()});
        if (!unpacked.has_value()) {
            std::cerr << "invalid stereo frame\n";
            return false;
        }
        hand_pointer::StereoImage image = *unpacked;
        image.device_timestamp_ns = frame_ts_ns;
        image.frame_number = view->frame_number;
        if (options.swap_eyes) {
            // P1-9 acceptance #2 test aid: hand the right plane to the left
            // detector and vice versa, so the probe sees the opposite eye
            // characteristics and should lock the opposite assignment.
            std::swap(image.left, image.right);
        }

        std::vector<hand_pointer::HandCandidate> left_candidates;
        std::vector<hand_pointer::HandCandidate> right_candidates;
        const auto proc_started = std::chrono::steady_clock::now();
        if (!backend->process(image, &left_candidates, &right_candidates,
                              &error)) {
            std::cerr << "MediaPipe failed: " << error << '\n';
            return false;
        }
        const double this_proc_ms =
            std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - proc_started)
                .count();
        if (!preroll) proc_ms.push_back(this_proc_ms);
        if (self_check_active) {
            const auto left_report = left_stats->last_variant_report();
            const auto right_report = right_stats->last_variant_report();
            if (left_report.evaluated) {
                left_trial.observe(left_report.raw_hit,
                                   left_report.enhanced_hit);
            }
            if (right_report.evaluated) {
                right_trial.observe(right_report.raw_hit,
                                    right_report.enhanced_hit);
            }
            ++self_check_frames;
            const auto now = std::chrono::steady_clock::now();
            const auto window_ms =
                std::chrono::duration_cast<std::chrono::milliseconds>(
                    now - started)
                    .count();
            if (self_check_frames >= kSelfCheckFrames ||
                window_ms >= kSelfCheckMaxWindow.count()) {
                self_check_active = false;
                // Legacy hand-measured defaults on CV10: left eye raw, right
                // eye CLAHE. They win ties (both variants covering the
                // window), and are only abandoned when they fail on this unit.
                const auto left_decision =
                    hand_pointer::decide_variant(left_trial, true);
                const auto right_decision =
                    hand_pointer::decide_variant(right_trial, false);
                const auto mode_for =
                    [](hand_pointer::VariantDecisionKind kind) -> VariantMode {
                    switch (kind) {
                        case hand_pointer::VariantDecisionKind::kLockRaw:
                            return VariantMode::kRawOnly;
                        case hand_pointer::VariantDecisionKind::kLockClahe:
                            return VariantMode::kClaheOnly;
                        default:
                            return VariantMode::kBoth;
                    }
                };
                const auto is_lock = [](hand_pointer::VariantDecisionKind k) {
                    return k == hand_pointer::VariantDecisionKind::kLockRaw ||
                           k == hand_pointer::VariantDecisionKind::kLockClahe;
                };
                VariantMode locked_left = mode_for(left_decision.kind);
                VariantMode locked_right = mode_for(right_decision.kind);
                if (is_lock(left_decision.kind) &&
                    is_lock(right_decision.kind)) {
                    self_check_status = "locked";
                } else if (is_lock(left_decision.kind) ||
                           is_lock(right_decision.kind)) {
                    self_check_status = "partial";
                } else if (left_decision.kind ==
                               hand_pointer::VariantDecisionKind::kKeepBoth ||
                           right_decision.kind ==
                               hand_pointer::VariantDecisionKind::kKeepBoth) {
                    self_check_status = "keep_both";
                } else {
                    self_check_status = "undetermined";
                }

                // Lock in place instead of rebuilding the detectors. The
                // winning variant's landmarker has been fed every frame since
                // creation, so it keeps its temporal tracking lock; the
                // losing landmarker is closed so it is never fed again.
                // Rebuilding via create() was measured at ~6.2 s for two eyes
                // (over the 3 s budget) and reset the tracker, after which the
                // right eye's CLAHE palm detector failed to re-acquire on
                // c3fix.hvrds for the rest of the replay.
                const auto lock_started = std::chrono::steady_clock::now();
                left_stats->lock_variant(locked_left);
                right_stats->lock_variant(locked_right);
                left_config.variant_mode = locked_left;
                right_config.variant_mode = locked_right;
                locked_at = std::chrono::steady_clock::now();
                have_lock_time = true;
                processed_at_lock = processed;
                const auto lock_ms =
                    std::chrono::duration_cast<std::chrono::milliseconds>(
                        locked_at - lock_started)
                        .count();
                const auto total_ms =
                    std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now() - started)
                        .count();
                char left_rates[64];
                char right_rates[64];
                std::snprintf(left_rates, sizeof(left_rates),
                              "cov_raw=%.3f cov_clahe=%.3f",
                              left_decision.raw_coverage,
                              left_decision.clahe_coverage);
                std::snprintf(right_rates, sizeof(right_rates),
                              "cov_raw=%.3f cov_clahe=%.3f",
                              right_decision.raw_coverage,
                              right_decision.clahe_coverage);
                const bool legacy_match =
                    locked_left == VariantMode::kRawOnly &&
                    locked_right == VariantMode::kClaheOnly;
                std::cout << "[variant-self-check] frames="
                          << self_check_frames << " window_ms=" << window_ms
                          << " L(frames=" << left_trial.frames
                          << " raw_hits=" << left_trial.raw_hits
                          << " clahe_hits=" << left_trial.clahe_hits
                          << " both=" << left_trial.both_hits
                          << " raw_wins=" << left_trial.raw_wins
                          << " clahe_wins=" << left_trial.clahe_wins << ' '
                          << left_rates << " -> " << left_decision.kind_name()
                          << ")"
                          << " R(frames=" << right_trial.frames
                          << " raw_hits=" << right_trial.raw_hits
                          << " clahe_hits=" << right_trial.clahe_hits
                          << " both=" << right_trial.both_hits
                          << " raw_wins=" << right_trial.raw_wins
                          << " clahe_wins=" << right_trial.clahe_wins << ' '
                          << right_rates << " -> " << right_decision.kind_name()
                          << ")"
                          << " mode_L=" << variant_mode_name(locked_left)
                          << " mode_R=" << variant_mode_name(locked_right)
                          << " lock_ms=" << lock_ms
                          << " total_ms=" << total_ms
                          << " status=" << self_check_status
                          << " legacy_match=" << (legacy_match ? 1 : 0)
                          << '\n';
                std::cout.flush();
            }
        }
        if (preroll) {
            continue;  // fed to the detector on purpose, never scored
        }
        if (!self_check_active) proc_ms_locked.push_back(this_proc_ms);
        auto observation = pairer.pair_best(
            left_candidates, right_candidates, frame_ts_ns);
        if (observation.has_value()) {
            ++accepted;
            for (std::size_t i = 0; i < hand_pointer::kHandLandmarkCount; ++i) {
                if (observation->landmark_measured[i]) {
                    ++landmarks_measured_total;
                }
            }
            ray_gaps.push_back(observation->quality.index_ray_gap_m * 1000.0);
            if (observation->quality.chirality_measured) {
                chiralities.push_back(observation->quality.chirality);
            }
            if (observation->side == hand_pointer::HandSide::kLeft) {
                ++left_side_frames;
            }
            if (observation->quality.chirality_conflict) {
                ++side_conflicts;
            }
            observation->wrist.position_m = wrist_filter.filter(
                observation->wrist.position_m,
                observation->timestamp_ns);
            observation->index_tip.position_m = index_filter.filter(
                observation->index_tip.position_m,
                observation->timestamp_ns);
            observation->thumb_tip.position_m = thumb_filter.filter(
                observation->thumb_tip.position_m,
                observation->timestamp_ns);
            // Palm centre: midpoint of the filtered wrist and the middle-finger
            // root, the hand's mirror-symmetric axis. The index fingertip sits
            // on the thumb side, which is why a centred left hand used to put
            // the cursor slightly right of centre while a right hand sat on it.
            Eigen::Vector3d palm_center = Eigen::Vector3d::Zero();
            bool has_palm_center = false;
            const auto middle_mcp = static_cast<std::size_t>(
                hand_pointer::HandLandmarkIndex::kMiddleMcp);
            if (observation->landmark_measured[middle_mcp]) {
                palm_center = palm_filter.filter(
                    0.5 * (observation->wrist.position_m +
                           observation->landmarks_m[middle_mcp].position_m),
                    observation->timestamp_ns);
                has_palm_center = true;
            }
            const auto gesture_result =
                hand_pointer::classify_gesture(*observation);
            const auto gesture_decision = gesture_stabilizer.update(
                gesture_result, observation->timestamp_ns);
            ++gesture_counts[static_cast<int>(gesture_result.gesture)];
            ++gesture_stable_counts[static_cast<int>(gesture_decision.gesture)];
            if (gesture_decision.raw != last_raw_gesture) {
                ++gesture_raw_switches;
            }
            if (gesture_decision.gesture != last_stable_gesture) {
                ++gesture_stable_switches;
            }
            last_raw_gesture = gesture_decision.raw;
            last_stable_gesture = gesture_decision.gesture;
            const auto& fingers = gesture_result.fingers;
            char finger_bits[6] = {
                fingers.thumb ? '1' : '0', fingers.index ? '1' : '0',
                fingers.middle ? '1' : '0', fingers.ring ? '1' : '0',
                fingers.pinky ? '1' : '0', '\0'};
            char bend_text[48] = {0};
            std::snprintf(bend_text, sizeof(bend_text),
                          "%.0f,%.0f,%.0f,%.0f,%.0f",
                          gesture_result.bend_deg[0],
                          gesture_result.bend_deg[1],
                          gesture_result.bend_deg[2],
                          gesture_result.bend_deg[3],
                          gesture_result.bend_deg[4]);
            const auto pinch_event = pinch.update(*observation);
            presses += pinch_event.pressed ? 1 : 0;
            releases += pinch_event.released ? 1 : 0;
            const auto pointer_sample =
                pointer.map(*observation, observation->timestamp_ns,
                            pinch_event);
            publish_pointer(
                udp.get(), udp_sequence++, pointer_sample,
                pinch.state() == hand_pointer::PinchState::kPinched,
                (observation->index_tip.position_m -
                 observation->thumb_tip.position_m).norm() * 1000.0,
                observation->quality.palm_length_m * 1000.0, *observation,
                static_cast<int>(gesture_decision.raw),
                static_cast<int>(gesture_decision.gesture), palm_center,
                has_palm_center);
            const auto& wrist = observation->wrist.position_m;
            const auto& index = observation->index_tip.position_m;
            const auto& thumb = observation->thumb_tip.position_m;
            std::cout << "frame=" << view->frame_number
                      << " i=" << bright_index
                      << " left_candidates=" << left_candidates.size()
                      << " right_candidates=" << right_candidates.size()
                      << " wrist=" << wrist.transpose()
                      << " index=" << index.transpose()
                      << " thumb=" << thumb.transpose()
                      << " palmc=" << palm_center.transpose()
                      << " gap_mm=" << (index - thumb).norm() * 1000.0
                      << " palm_mm="
                      << observation->quality.palm_width_m * 1000.0
                      << " palm_len_mm="
                      << observation->quality.palm_length_m * 1000.0
                      // Which hand the geometry says. Independent of the label
                      // each eye printed, which is the whole point: the two
                      // disagree on real data while this cannot.
                      << " chir3d="
                      << (observation->quality.chirality_measured
                              ? observation->quality.chirality
                              : 0.0)
                      << " side3d=" << side_text(observation->side)
                      << " ray_gap_mm="
                      << observation->quality.index_ray_gap_m * 1000.0
                      << " pinch="
                      << (pinch.state() == hand_pointer::PinchState::kPinched
                              ? "pinched"
                              : "open")
                      << " reason="
                      << hand_pointer::pinch_reason_text(pinch_event.reason)
                      << " tracked=" << pointer_sample.tracked
                      << " pressed=" << pointer_sample.select_pressed
                      << " released=" << pointer_sample.select_released
                      << " pinch_pressed=" << pinch_event.pressed
                      << " pinch_released=" << pinch_event.released
                      << " gesture="
                      << hand_pointer::gesture_name(gesture_result.gesture)
                      << " gstable="
                      << hand_pointer::gesture_name(gesture_decision.gesture)
                      << " gvotes=" << gesture_decision.votes
                      << " fingers=" << finger_bits
                      << " gbend=" << bend_text
                      << " gtmcp=" << gesture_result.thumb_mcp_bend_deg
                      << " gspread=" << gesture_result.thumb_spread
                      << " gtalign=" << gesture_result.thumb_axis_alignment
                      << " aim=" << pointer_sample.aim_forward.transpose()
                      << '\n';
        } else {
            wrist_filter.reset();
            index_filter.reset();
            thumb_filter.reset();
            palm_filter.reset();
            auto missing = hand_pointer::HandObservation{};
            missing.timestamp_ns = frame_ts_ns;
            const auto pinch_event = pinch.update(missing);
            const auto gesture_decision =
                gesture_stabilizer.update_missing(frame_ts_ns);
            if (gesture_decision.gesture != last_stable_gesture) {
                ++gesture_stable_switches;
                last_stable_gesture = gesture_decision.gesture;
            }
            // A rejected frame can still emit a release (the press gives up
            // after max_missing_ms), so the tally has to happen here too --
            // otherwise the summary counts only the releases it happens to see
            // on accepted frames and an A/B on the tolerance cannot be read.
            presses += pinch_event.pressed ? 1 : 0;
            releases += pinch_event.released ? 1 : 0;
            // A receiver has to be told that tracking stopped, or it keeps
            // aiming with the last good vector and calls it live.
            publish_missing(udp.get(), udp_sequence++, frame_ts_ns,
                            pinch.state() == hand_pointer::PinchState::kPinched,
                            pinch_event);
            const auto reject = summarise_rejections(
                pairer, left_candidates, right_candidates);
            if (!options.dump_dir.empty() && dumped_frames < options.dump_limit) {
                // Both planes, always together: a stereo failure is a claim
                // about the pair, and one eye alone cannot show whether the
                // other one disagreed or simply saw nothing.
                dump_plane(options.dump_dir, "L", view->frame_number,
                           image.left.data(), image.left.size());
                dump_plane(options.dump_dir, "R", view->frame_number,
                           image.right.data(), image.right.size());
                ++dumped_frames;
            }
            std::cout << "frame=" << view->frame_number
                      << " i=" << bright_index
                      << " left_candidates=" << left_candidates.size()
                      << " right_candidates=" << right_candidates.size()
                      << " no_right_pair"
                      // A rejected frame is the only place the pinch state can
                      // go stale, so its verdict belongs on this line: without
                      // it "coasting" and "released" look identical in the log.
                      << " pinch="
                      << (pinch.state() == hand_pointer::PinchState::kPinched
                              ? "pinched"
                              : "open")
                      << " reason="
                      << hand_pointer::pinch_reason_text(pinch_event.reason)
                      << " missing=" << pinch.missing_frames()
                      << " missing_ms=" << pinch.missing_ms();
            if (!reject.any_combination) {
                std::cout << " rejects=no_candidates";
            } else {
                // `worst` is the combination that got furthest through the
                // gates: the earlier ones were refused before any measurement,
                // so its numbers are the only informative ones on the line.
                const auto& diagnosis = reject.furthest;
                std::cout << " rejects=" << reject.tally
                          << " worst="
                          << hand_pointer::pair_reject_reason_text(
                                 diagnosis.reason)
                          << " lscale_px=" << diagnosis.left_scale_px
                          << " rscale_px=" << diagnosis.right_scale_px
                          << " scale_ratio=" << diagnosis.scale_ratio
                          << " epi_px=" << diagnosis.epipolar_px
                          << " lconf=" << diagnosis.left_confidence
                          << " rconf=" << diagnosis.right_confidence
                          << " lside=" << side_text(diagnosis.left_side)
                          << " rside=" << side_text(diagnosis.right_side)
                          // The 3D chirality is the number that decides
                          // whether a wrong_side rejection is real: two views
                          // labelling opposite hands is common, two views
                          // triangulating to a mirrored palm is not.
                          << " chir3d=" << (diagnosis.chirality_measured
                                                ? diagnosis.chirality
                                                : 0.0);
                if (diagnosis.reason ==
                    hand_pointer::PairRejectReason::kTriangulationInvalid) {
                    const auto& tri = diagnosis.failing_landmark_result;
                    std::cout << " bad_landmark="
                              << landmark_text(diagnosis.failing_landmark)
                              << " tri_reject="
                              << hand_pointer::triangulation_reject_text(
                                     tri.reject)
                              << " tri_pos=" << tri.position_m.transpose()
                              << " reproj_px=" << tri.reprojection_error_px
                              << " tri_gap_mm=" << tri.ray_gap_m * 1000.0;
                }
            }
            std::cout << '\n';
        }
        ++processed;
        // Flushed per frame so the headless harness can read the transcript as
        // a live signal. Through an adb pipe stdout is block-buffered and
        // delivers ~30 lines at a time, so "the hand is up now" arrived up to
        // five seconds late -- long enough for the operator to have moved on.
        std::cout.flush();
    }
    const auto finished_at = std::chrono::steady_clock::now();
    const auto elapsed = std::chrono::duration<double>(finished_at - started);
    double post_lock_hz = 0.0;
    if (have_lock_time) {
        const int post_frames = processed - processed_at_lock;
        const double post_seconds =
            std::chrono::duration<double>(finished_at - locked_at).count();
        if (post_frames > 0 && post_seconds > 0.0) {
            post_lock_hz = post_frames / post_seconds;
        }
    }
    if (self_check_active) {
        // The run ended before the probe window closed (short replay or a
        // short live trial): the detectors stayed on kBoth, which is the safe
        // outcome, but the assignment was never decided.
        self_check_status = "incomplete";
    }

    double ray_gap_median_mm = 0.0;
    if (!ray_gaps.empty()) {
        std::sort(ray_gaps.begin(), ray_gaps.end());
        const std::size_t middle = ray_gaps.size() / 2;
        ray_gap_median_mm = ray_gaps.size() % 2 == 0
                                ? 0.5 * (ray_gaps[middle - 1] + ray_gaps[middle])
                                : ray_gaps[middle];
    }
    double chirality_median = 0.0;
    if (!chiralities.empty()) {
        std::sort(chiralities.begin(), chiralities.end());
        chirality_median = chiralities[chiralities.size() / 2];
    }
    const double both_rate =
        processed > 0 ? static_cast<double>(accepted) / processed : 0.0;
    std::cout << "backend-smoke complete source="
              << (replaying ? "replay" : "camera")
              << " mode=" << (options.live_stream ? "live-stream" : "video")
              << " processed=" << processed << " accepted=" << accepted
              << " both_rate=" << both_rate
              // Mean measured landmarks out of 21. 21 means every point
              // was triangulated; lower means the presence gate skipped
              // occluded ones (or nothing was detected at all).
              << " lm21_avg="
              << (accepted > 0
                      ? static_cast<double>(landmarks_measured_total) / accepted
                      : 0.0)
              << " ray_gap_median_mm=" << ray_gap_median_mm
              << " presses=" << presses << " releases=" << releases
              // A left-hand count above zero means either a left hand was in
              // shot or the chirality sign is the wrong way round for this rig;
              // the two are told apart by the sign of chir3d_median.
              << " chir3d_median=" << chirality_median
              << " side3d_left=" << left_side_frames
              // Frames where the 3D chirality said "not a right hand" while
              // both eyes said it was one. Non-zero is the finger pointing at
              // the gate that used to cost a third of a palm-facing run.
              << " side_conflicts=" << side_conflicts
              // Rule-based gesture tally over accepted frames. Every accepted
              // frame lands in exactly one bucket, so the counts sum to
              // `accepted`.
              << " gestures=None:" << gesture_counts[0]
              << ",Closed_Fist:" << gesture_counts[1]
              << ",Open_Palm:" << gesture_counts[2]
              << ",Pointing_Up:" << gesture_counts[3]
              << ",Thumb_Down:" << gesture_counts[4]
              << ",Thumb_Up:" << gesture_counts[5]
              << ",Victory:" << gesture_counts[6]
              << ",ILoveYou:" << gesture_counts[7]
              // The same tally after GestureStabilizer (window 5, confirm 3,
              // trailing run 2, 300 ms coast). Switches count every change of
              // the reported label: raw over accepted frames, stable over all
              // frames including the ones a long hole dropped to None.
              << " gestures_stable=None:" << gesture_stable_counts[0]
              << ",Closed_Fist:" << gesture_stable_counts[1]
              << ",Open_Palm:" << gesture_stable_counts[2]
              << ",Pointing_Up:" << gesture_stable_counts[3]
              << ",Thumb_Down:" << gesture_stable_counts[4]
              << ",Thumb_Up:" << gesture_stable_counts[5]
              << ",Victory:" << gesture_stable_counts[6]
              << ",ILoveYou:" << gesture_stable_counts[7]
              << " gesture_switches_raw=" << gesture_raw_switches
              << " gesture_switches_stable=" << gesture_stable_switches
              // Repeated on the summary line so a transcript carries the
              // smoothing it was produced with: latency numbers without the
              // window are not comparable.
              << " median_window=" << options.median_window
              << " gate=" << (options.use_ratio_gate ? "ratio" : "mm")
              << " dual_gate=" << (options.use_dual_ratio_gate ? 1 : 0)
              << " enter_ratio=" << options.enter_ratio
              << " enter_ratio_3d=" << options.enter_ratio_3d
              << " min_detect=" << options.min_detect_confidence
              // Zero attempts on a clean capture is the whole zero-trigger
              // claim: a crop that is never taken cannot move a landmark.
              << " roi_attempts=" << left_stats->roi_attempts() + right_stats->roi_attempts()
              << " roi_hits=" << left_stats->roi_hits() + right_stats->roi_hits()
              << " roi_L=" << left_stats->roi_attempts() << '/' << left_stats->roi_hits()
              << " roi_R=" << right_stats->roi_attempts() << '/' << right_stats->roi_hits()
              // Which variant each eye actually ran at the end, and how the
              // choice was made: self-check result or the explicit A/B flag.
              << " variant_L=" << variant_mode_name(left_config.variant_mode)
              << " variant_R=" << variant_mode_name(right_config.variant_mode)
              << " self_check=" << self_check_status
              << " post_lock_hz=" << post_lock_hz
              // How far behind the sensor the loop is. On the live path the
              // reader thread runs at the illuminator cadence and this loop at
              // the inference cadence, so a non-zero count is normal; it is
              // here so that a burst of it can be told from a healthy drain.
              << " pump_overwritten=" << pump.overwritten()
              // How many times the stream had to be reopened. A live trial that
              // ends normally but reports several of these is still usable;
              // one that reports zero and dies is the wedge coming back.
              << " reconnects=" << reconnects
              << " rate_hz=" << processed / elapsed.count()
              << " proc_ms_p50=" << pct_ms(proc_ms, 0.50)
              << " proc_ms_p95=" << pct_ms(proc_ms, 0.95)
              << " proc_ms_max=" << pct_ms(proc_ms, 1.0)
              << " locked_n=" << proc_ms_locked.size()
              << " locked_proc_ms_p50=" << pct_ms(proc_ms_locked, 0.50)
              << " locked_proc_ms_p95=" << pct_ms(proc_ms_locked, 0.95)
              << '\n';
    // Same two hard lines the reference pipeline is judged by. A capture this
    // fails is a capture problem, not a threshold to relax.
    const bool pass = both_rate >= 0.90 && ray_gap_median_mm <= 5.0;
    std::cout << "verdict " << (pass ? "PASS" : "FAIL")
              << " (both_rate>=0.90 and ray_gap_median_mm<=5.0)\n";
    return pass;
}
#endif

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        usage();
        return 2;
    }

    // Switches are positional-argument-hostile, so they are only accepted at
    // the very end: dropping them before parsing keeps every subcommand's
    // argument count unchanged.
    SmokeOptions options;
    while (argc > 2) {
        const std::string tail = argv[argc - 1];
        if (tail.rfind("--min-detect=", 0) == 0) {
            options.min_detect_confidence =
                static_cast<float>(std::atof(tail.c_str() + 13));
            if (options.min_detect_confidence <= 0.0F ||
                options.min_detect_confidence > 1.0F) {
                usage();
                return 2;
            }
        } else if (tail.rfind("--dump-rejects=", 0) == 0) {
            options.dump_dir = tail.substr(15);
            if (options.dump_dir.empty()) {
                usage();
                return 2;
            }
        } else if (tail.rfind("--dump-limit=", 0) == 0) {
            options.dump_limit = std::atoi(tail.c_str() + 13);
            if (options.dump_limit <= 0) {
                usage();
                return 2;
            }
        } else if (tail == "--cpu") {
            // Same recording, same code, CPU delegate: the only clean way to
            // attribute a rate change to the delegate rather than to the run.
            options.use_gpu = false;
        } else if (tail == "--no-clahe") {
            options.variant_strategy = VariantStrategy::kRawOnly;
        } else if (tail == "--clahe-only") {
            options.variant_strategy = VariantStrategy::kClaheOnly;
        } else if (tail == "--per-eye-variant" || tail == "--fixed-per-eye") {
            // Legacy hardcoded split (left raw, right CLAHE), kept for A/B on
            // a recording; the default is now the P1-9 startup self-check.
            options.variant_strategy = VariantStrategy::kFixedPerEye;
        } else if (tail == "--self-check") {
            // Already the default; spelled out so a transcript says which
            // variant path produced it.
            options.variant_strategy = VariantStrategy::kSelfCheck;
        } else if (tail.rfind("--preview-port=", 0) == 0) {
            options.preview_port = std::atoi(tail.c_str() + 15);
            if (options.preview_port <= 0 || options.preview_port > 65535) {
                usage();
                return 2;
            }
        } else if (tail == "--swap-eyes") {
            // P1-9 acceptance #2 test aid: swap the two image planes so the
            // self-check has to lock the opposite assignment.
            options.swap_eyes = true;
        } else if (tail == "--with-raw") {
            // The pre-2026-12-14 path: raw *and* CLAHE on both eyes, two
            // inferences per eye. Kept so any rate claim can be re-measured
            // against the baseline instead of being taken on faith.
            options.variant_strategy = VariantStrategy::kBoth;
        } else if (tail == "--roi-retry") {
            // Opt-in, for the A/B on a fixed capture.
            options.use_roi_retry = true;
        } else if (tail == "--no-live-stream") {
            // The pre-async path, kept for the A/B: same frames, same model,
            // one blocking DetectForVideo per variant instead of a callback.
            options.live_stream = false;
        } else if (tail == "--no-ratio-gate") {
            // The pre-change absolute 45/55 mm gate, for the A/B on a capture.
            options.use_ratio_gate = false;
        } else if (tail.rfind("--enter-ratio=", 0) == 0) {
            options.enter_ratio = std::atof(tail.c_str() + 14);
            if (!(options.enter_ratio > 0.0 && options.enter_ratio < 2.0)) {
                usage();
                return 2;
            }
        } else if (tail.rfind("--release-ratio=", 0) == 0) {
            options.release_ratio = std::atof(tail.c_str() + 16);
            if (!(options.release_ratio > 0.0 && options.release_ratio < 2.0)) {
                usage();
                return 2;
            }
        } else if (tail == "--single-ratio-gate") {
            // Pre-2026-12-23 gate: enter_ratio/release_ratio against the 3D
            // gap only, for the A/B on a capture.
            options.use_dual_ratio_gate = false;
        } else if (tail.rfind("--enter-ratio-3d=", 0) == 0) {
            options.enter_ratio_3d = std::atof(tail.c_str() + 17);
            if (!(options.enter_ratio_3d > 0.0 && options.enter_ratio_3d < 2.0)) {
                usage();
                return 2;
            }
        } else if (tail.rfind("--release-ratio-3d=", 0) == 0) {
            options.release_ratio_3d = std::atof(tail.c_str() + 19);
            if (!(options.release_ratio_3d > 0.0 && options.release_ratio_3d < 2.0)) {
                usage();
                return 2;
            }
        } else if (tail == "--no-reconnect") {
            // Restores the pre-change behaviour: the first wedge ends the run.
            options.reconnect = false;
        } else if (tail.rfind("--stale-ms=", 0) == 0) {
            // A/B between the 1 s default and the 4 s the Windows reference
            // uses, on the same device and the same run length.
            options.stale_tolerance_ms = std::atoi(tail.c_str() + 11);
            if (options.stale_tolerance_ms < 100) {
                usage();
                return 2;
            }
        } else if (tail.rfind("--udp=", 0) == 0) {
            options.udp_target = tail.substr(6);
            if (options.udp_target.empty()) {
                usage();
                return 2;
            }
        } else if (tail.rfind("--max-reproj-px=", 0) == 0) {
            options.max_reprojection_px = std::atof(tail.c_str() + 16);
            if (!(options.max_reprojection_px > 0.0)) {
                usage();
                return 2;
            }
        } else if (tail.rfind("--max-missing-ms=", 0) == 0) {
            options.max_missing_ms = std::atof(tail.c_str() + 17);
            if (options.max_missing_ms < 0.0) {
                usage();
                return 2;
            }
        } else if (tail.rfind("--min-missing-frames=", 0) == 0) {
            // 0 with --max-missing-ms=0 is the pre-coasting behaviour, which is
            // what an A/B against yesterday's numbers needs.
            options.min_missing_frames = std::atoi(tail.c_str() + 20);
            if (options.min_missing_frames < 0) {
                usage();
                return 2;
            }
        } else if (tail.rfind("--release-confirm=", 0) == 0) {
            options.release_confirm_frames = std::atoi(tail.c_str() + 18);
            if (options.release_confirm_frames < 1) {
                usage();
                return 2;
            }
        } else if (tail.rfind("--median-window=", 0) == 0) {
            options.median_window = std::atoi(tail.c_str() + 16);
            if (options.median_window < 1) {
                usage();
                return 2;
            }
        } else if (tail.rfind("--side-gate=", 0) == 0) {
            // any (default) = either hand is accepted and its side reported;
            // geometry = the 3D chirality decides the side and a left hand is
            // refused; strict = historical label equality; lenient trusts a
            // near-matching hand scale over the label; off gates on neither.
            const std::string value = tail.substr(12);
            if (value == "any") {
                options.side_policy = hand_pointer::SidePolicy::kAny;
            } else if (value == "geometry") {
                options.side_policy = hand_pointer::SidePolicy::kGeometry;
            } else if (value == "strict") {
                options.side_policy = hand_pointer::SidePolicy::kStrict;
            } else if (value == "lenient") {
                options.side_policy = hand_pointer::SidePolicy::kLenient;
            } else if (value == "off") {
                options.side_policy = hand_pointer::SidePolicy::kIgnore;
            } else {
                usage();
                return 2;
            }
        } else {
            break;
        }
        --argc;
    }

    const std::string command = argv[1];
    if (command == "capture" && (argc == 4 || argc == 5)) {
        const int frame_count = std::atoi(argv[2]);
        if (frame_count <= 0) {
            usage();
            return 2;
        }
        const char* device = argc == 5 ? argv[4] : "/dev/video2";
        return capture(frame_count, argv[3], device, options.preview_port)
                   ? 0
                   : 1;
    }
    if (command == "inspect" && argc == 3) {
        return inspect(argv[2]) ? 0 : 1;
    }
    if (command == "calibration" && argc == 3) {
        return print_calibration(argv[2]) ? 0 : 1;
    }
#ifdef HAND_POINTER_WITH_MEDIAPIPE
    if (command == "backend-smoke" && argc == 6 &&
        std::string(argv[4]) == "--replay") {
        // Replaying a recording is how the C++ stack gets diffed against the
        // Python reference on identical frames; the frame budget is the file.
        return backend_smoke(argv[2], argv[3], std::numeric_limits<int>::max(),
                             "/dev/video2", argv[5], options)
                   ? 0
                   : 1;
    }
    if (command == "backend-smoke" && (argc == 5 || argc == 6)) {
        const int frame_count = std::atoi(argv[4]);
        if (frame_count <= 0) {
            usage();
            return 2;
        }
        const char* device = argc == 6 ? argv[5] : "/dev/video2";
        return backend_smoke(argv[2], argv[3], frame_count, device, {},
                             options)
                   ? 0
                   : 1;
    }
#endif

    usage();
    return 2;
}
