#include "hand_pointer/mediapipe_hand_backend.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>

#include <opencv2/imgproc.hpp>

#include "mediapipe/framework/formats/image.h"
#include "mediapipe/framework/formats/image_frame.h"
#include "mediapipe/tasks/cc/vision/hand_landmarker/hand_landmarker.h"

#include "hand_pointer/image_conversion.h"

namespace hand_pointer {
namespace {

using mediapipe::Image;
using mediapipe::ImageFormat;
using mediapipe::ImageFrame;
using mediapipe::tasks::vision::hand_landmarker::HandLandmarker;
using mediapipe::tasks::vision::hand_landmarker::HandLandmarkerOptions;
using mediapipe::tasks::vision::hand_landmarker::HandLandmarkerResult;
using mediapipe::tasks::vision::core::RunningMode;

// The reference pipeline's tuning (tools/hand_tracking/detect.py). Do not
// "improve" these without re-measuring detection rate on a real capture: the
// 2.0/8x8 pair is what took one capture from 0/232 detections to 97.4%.
constexpr double kClaheClipLimit = 2.0;
constexpr int kClaheTileSize = 8;
/// Unsharp strength for the zoom retry's crop. Tuned against the one capture
/// where the crop is visibly enough for a person and not enough for the palm
/// detector: without it the retry found nothing at all, and the point is to
/// recover the edges the right eye lost, not to invent detail.
constexpr double kZoomUnsharpSigma = 1.2;
constexpr double kZoomUnsharpGain = 0.8;

bool set_error(std::string* error, const std::string& message) {
    if (error != nullptr) {
        *error = message;
    }
    return false;
}

HandSide resolve_side(const HandLandmarkerResult& result,
                      std::size_t hand_index,
                      bool swap_handedness) {
    bool right = true;
    if (hand_index < result.handedness.size() &&
        !result.handedness[hand_index].categories.empty()) {
        const auto& category = result.handedness[hand_index].categories.front();
        const std::string label =
            category.display_name.value_or(
                category.category_name.value_or("Right"));
        right = label == "Right";
    }
    if (swap_handedness) {
        right = !right;
    }
    return right ? HandSide::kRight : HandSide::kLeft;
}

double min_landmark_score(
    const mediapipe::tasks::components::containers::NormalizedLandmarks&
        landmarks,
    std::initializer_list<int> landmark_indices) {
    double score = 1.0;
    for (const int landmark_index : landmark_indices) {
        if (landmark_index < 0 ||
            static_cast<std::size_t>(landmark_index) >=
                landmarks.landmarks.size()) {
            return 0.0;
        }
        const auto& landmark =
            landmarks.landmarks[static_cast<std::size_t>(landmark_index)];
        if (landmark.presence.has_value()) {
            score = std::min(score, static_cast<double>(*landmark.presence));
        }
    }
    return score;
}

Eigen::Vector2d pixel_position(
    const mediapipe::tasks::components::containers::NormalizedLandmarks&
        landmarks,
    int landmark_index,
    int width,
    int height) {
    const auto& landmark =
        landmarks.landmarks[static_cast<std::size_t>(landmark_index)];
    return {landmark.x * static_cast<double>(width),
            landmark.y * static_cast<double>(height)};
}

/// One variant's answer for one frame, kept together so the two variants can
/// be compared before either is emitted.
struct ViewDetection {
    std::vector<HandCandidate> candidates;
    bool has_index_tip = false;
    Eigen::Vector2d index_tip_px = Eigen::Vector2d::Zero();
};

/// Copies a frame into the SRGB image the landmarker runs on.
///
/// The frame is heap-allocated and shared rather than a local because
/// live-stream detection is asynchronous: the packet keeps the pixels alive
/// after `DetectAsync` returns, so whoever owns the buffer has to outlive the
/// call, not just the submit.
Image make_image(const std::uint8_t* y8,
                 int width,
                 int height,
                 int stride) {
    auto frame = std::make_shared<ImageFrame>(
        ImageFormat::SRGB, width, height,
        ImageFrame::kDefaultAlignmentBoundary);
    y8_to_rgb(y8, width, height, stride, frame->MutablePixelData(),
              frame->WidthStep());
    return Image(frame);
}

void fill_view(const HandLandmarkerResult& result,
               const MediaPipeHandDetectorConfig& config,
               int width,
               int height,
               ViewDetection* out) {
    out->candidates.clear();
    out->has_index_tip = false;

    // Driven by the landmarks, not by the handedness array: the landmark model
    // is what actually produced an answer, and treating a missing label as a
    // missing hand would throw away every detection in an IMAGE-mode graph that
    // omits it. `resolve_side` already defaults the label when absent.
    const std::size_t hand_count = result.hand_landmarks.size();
    out->candidates.reserve(hand_count);
    for (std::size_t hand_index = 0; hand_index < hand_count; ++hand_index) {
        const auto& landmarks = result.hand_landmarks[hand_index];
        if (landmarks.landmarks.size() < 21) {
            continue;
        }

        HandCandidate candidate;
        candidate.found = true;
        candidate.side =
            resolve_side(result, hand_index, config.swap_handedness);
        const bool have_label =
            hand_index < result.handedness.size() &&
            !result.handedness[hand_index].categories.empty();
        candidate.confidence =
            have_label ? std::clamp(static_cast<double>(
                                        result.handedness[hand_index]
                                            .categories.front()
                                            .score),
                                    0.0, 1.0)
                       : 1.0;
        candidate.confidence *=
            min_landmark_score(landmarks, {0, 8, 4, 5, 17});
        // All 21, in MediaPipe's own order, with the per-point presence the
        // model reports. Copying five of them was throwing away work the
        // network had already done: the landmarks are a fixed 21-point output,
        // not something computed per point.
        for (std::size_t i = 0; i < kHandLandmarkCount; ++i) {
            candidate.landmarks_px[i] =
                pixel_position(landmarks, static_cast<int>(i), width, height);
            const auto& landmark = landmarks.landmarks[i];
            candidate.landmark_presence[i] =
                landmark.presence.has_value()
                    ? static_cast<double>(*landmark.presence)
                    : 1.0;
        }
        candidate.hand_scale_px =
            (candidate.landmarks_px[static_cast<std::size_t>(
                 HandLandmarkIndex::kIndexTip)] -
             candidate.landmarks_px[static_cast<std::size_t>(
                 HandLandmarkIndex::kWrist)])
                .norm();
        out->candidates.push_back(candidate);
    }
    if (!out->candidates.empty()) {
        out->has_index_tip = true;
        out->index_tip_px =
            out->candidates.front()
                .landmarks_px[static_cast<std::size_t>(
                    HandLandmarkIndex::kIndexTip)];
    }
}

/// The mailbox a live-stream result callback writes into.
///
/// One per landmarker, not one per detector: the callback runs on a MediaPipe
/// thread and two variants sharing a mailbox could hand the raw answer to the
/// CLAHE reader.
struct StreamWorker {
    std::unique_ptr<HandLandmarker> landmarker;
    std::mutex mutex;
    std::condition_variable ready;
    bool has_result = false;
    std::int64_t result_ts = -1;
    std::optional<absl::StatusOr<HandLandmarkerResult>> result;
};

void install_callback(HandLandmarkerOptions* options, StreamWorker* worker) {
    options->result_callback =
        [worker](absl::StatusOr<HandLandmarkerResult> result, const Image&,
                 std::int64_t timestamp_ms) {
            std::lock_guard<std::mutex> lock(worker->mutex);
            worker->result = std::move(result);
            worker->result_ts = timestamp_ms;
            worker->has_result = true;
            worker->ready.notify_all();
        };
}

bool submit(StreamWorker* worker,
            Image image,
            std::int64_t timestamp_ms,
            std::string* error) {
    {
        std::lock_guard<std::mutex> lock(worker->mutex);
        // Anything still sitting in the mailbox belongs to an earlier frame.
        // Dropping it here means a late callback can never be read as this
        // frame's answer.
        worker->has_result = false;
        worker->result_ts = -1;
        worker->result.reset();
    }
    const auto status =
        worker->landmarker->DetectAsync(std::move(image), timestamp_ms);
    if (!status.ok()) {
        return set_error(error, "DetectAsync failed: " + status.ToString());
    }
    return true;
}

bool await_result(StreamWorker* worker,
                  std::int64_t timestamp_ms,
                  int timeout_ms,
                  HandLandmarkerResult* out,
                  std::string* error) {
    std::unique_lock<std::mutex> lock(worker->mutex);
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(timeout_ms);
    const bool arrived = worker->ready.wait_until(lock, deadline, [&] {
        return worker->has_result && worker->result_ts == timestamp_ms;
    });
    if (!arrived) {
        // Naming the timestamp the graph actually produced is the difference
        // between "the graph is too slow" and "the graph renumbers its
        // timestamps", and only the second one is fixable by matching on
        // arrival order instead.
        return set_error(error,
                         "DetectAsync result for timestamp " +
                             std::to_string(timestamp_ms) +
                             " did not arrive within " +
                             std::to_string(timeout_ms) +
                             " ms (last result timestamp: " +
                             (worker->has_result
                                  ? std::to_string(worker->result_ts)
                                  : std::string("none")) +
                             ")");
    }
    auto& slot = *worker->result;
    if (!slot.ok()) {
        return set_error(error, slot.status().ToString());
    }
    *out = std::move(*slot);
    worker->result.reset();
    return true;
}

bool detect_with_variant(StreamWorker* worker,
                         const std::uint8_t* y8,
                         int width,
                         int height,
                         int stride,
                         std::int64_t timestamp_ms,
                         const MediaPipeHandDetectorConfig& config,
                         ViewDetection* out,
                         std::string* error) {
    auto result_or = worker->landmarker->DetectForVideo(
        make_image(y8, width, height, stride), timestamp_ms);
    if (!result_or.ok()) {
        return set_error(error, result_or.status().ToString());
    }
    fill_view(result_or.value(), config, width, height, out);
    return true;
}

bool submit_variant(StreamWorker* worker,
                    const std::uint8_t* y8,
                    int width,
                    int height,
                    int stride,
                    std::int64_t timestamp_ms,
                    std::string* error) {
    return submit(worker, make_image(y8, width, height, stride), timestamp_ms,
                  error);
}

bool finish_variant(StreamWorker* worker,
                    std::int64_t timestamp_ms,
                    int timeout_ms,
                    const MediaPipeHandDetectorConfig& config,
                    int width,
                    int height,
                    ViewDetection* out,
                    std::string* error) {
    HandLandmarkerResult result;
    if (!await_result(worker, timestamp_ms, timeout_ms, &result, error)) {
        return false;
    }
    fill_view(result, config, width, height, out);
    return true;
}

}  // namespace

struct MediaPipeSingleViewDetector::Impl {
    MediaPipeHandDetectorConfig config;
    StreamWorker raw;
    StreamWorker enhanced;
    cv::Ptr<cv::CLAHE> clahe;
    std::int64_t previous_timestamp_ms = -1;
    // The variant choice is made against the last frame's answer, so a switch
    // between variants shows up as a jump. Without this the two answers are
    // indistinguishable and raw silently wins every frame.
    Eigen::Vector2d last_index_tip_px = Eigen::Vector2d::Zero();
    bool has_last_index_tip = false;

    /// Model bytes kept alive for the lazily built zoom detector. `create()`
    /// hands each landmarker its own copy, and a third one cannot be built
    /// later from a temporary that has already gone away.
    std::unique_ptr<std::string> model_asset;

    /// IMAGE-mode landmarker for the zoom retry. Stateless on purpose: the two
    /// live-stream workers have already consumed this frame's timestamp, and a
    /// second submit at the same timestamp is rejected by the graph.
    std::unique_ptr<HandLandmarker> zoom;
    /// Building it costs a model load, so a failure is remembered rather than
    /// retried on every frame that needs it.
    bool zoom_build_failed = false;

    std::uint64_t roi_attempts = 0;
    std::uint64_t roi_hits = 0;

    /// Latest full-frame per-variant outcome, read by the startup self-check.
    VariantFrameReport last_report;

    /// Live-stream callbacks run on MediaPipe's own threads and hold a raw
    /// pointer to the worker, so the landmarker has to be closed and destroyed
    /// before the mailbox it writes into goes away.
    ~Impl() {
        const auto close = [](StreamWorker& worker) {
            if (worker.landmarker) {
                (void)worker.landmarker->Close();
                worker.landmarker.reset();
            }
        };
        close(raw);
        close(enhanced);
        if (zoom) {
            zoom.reset();
        }
    }
};

MediaPipeSingleViewDetector::MediaPipeSingleViewDetector(
    std::unique_ptr<Impl> impl)
    : impl_(std::move(impl)) {}

MediaPipeSingleViewDetector::~MediaPipeSingleViewDetector() = default;

std::unique_ptr<MediaPipeSingleViewDetector>
MediaPipeSingleViewDetector::create(MediaPipeHandDetectorConfig config,
                                    std::string* error) {
    if (config.model_path.empty()) {
        set_error(error, "MediaPipe model path is empty");
        return nullptr;
    }

    std::ifstream model_file(config.model_path, std::ios::binary);
    if (!model_file) {
        set_error(error, "cannot open MediaPipe model: " + config.model_path);
        return nullptr;
    }
    auto model_bytes = std::make_unique<std::string>(
        std::istreambuf_iterator<char>(model_file),
        std::istreambuf_iterator<char>());
    if (model_bytes->empty()) {
        set_error(error, "cannot read MediaPipe model: " + config.model_path);
        return nullptr;
    }

    auto impl = std::make_unique<Impl>();
    impl->config = std::move(config);

    // Each landmarker owns its own copy: model_asset_buffer is a
    // unique_ptr<std::string>, and one buffer cannot be shared by two tasks.
    const auto build = [&impl, &model_bytes](StreamWorker* worker,
                                             std::string* build_error) {
        const auto& settings = impl->config;
        auto options = std::make_unique<HandLandmarkerOptions>();
        options->base_options.model_asset_buffer =
            std::make_unique<std::string>(*model_bytes);
        options->base_options.delegate =
            settings.use_gpu ? mediapipe::tasks::core::BaseOptions::GPU
                             : mediapipe::tasks::core::BaseOptions::CPU;
        options->running_mode = settings.use_live_stream
                                    ? RunningMode::LIVE_STREAM
                                    : RunningMode::VIDEO;
        options->num_hands = settings.max_hands;
        options->min_hand_detection_confidence =
            settings.min_hand_detection_confidence;
        options->min_hand_presence_confidence =
            settings.min_hand_presence_confidence;
        options->min_tracking_confidence = settings.min_tracking_confidence;
        if (settings.use_live_stream) {
            install_callback(options.get(), worker);
        }
        auto landmarker_or = HandLandmarker::Create(std::move(options));
        if (!landmarker_or.ok()) {
            return set_error(build_error, landmarker_or.status().ToString());
        }
        worker->landmarker = std::move(landmarker_or).value();
        return true;
    };

    // Only build the variants this eye actually runs. A variant that is never
    // fed still costs a graph init, a GPU context and its own copy of the
    // model, and on CV10 each eye wants exactly one of them (see
    // `VariantMode` for the per-eye measurements).
    const auto mode = impl->config.variant_mode;
    const bool want_enhanced =
        mode != MediaPipeHandDetectorConfig::VariantMode::kRawOnly;
    const bool want_raw =
        mode != MediaPipeHandDetectorConfig::VariantMode::kClaheOnly;

    if (want_raw) {
        if (!build(&impl->raw, error)) {
            return nullptr;
        }
    }
    if (want_enhanced) {
        if (!build(&impl->enhanced, error)) {
            return nullptr;
        }
        impl->clahe = cv::createCLAHE(kClaheClipLimit,
                                      cv::Size(kClaheTileSize, kClaheTileSize));
    }
    // Kept for the zoom retry, which builds its landmarker on first need
    // rather than at startup: a clean capture never pays for it.
    impl->model_asset = std::move(model_bytes);
    return std::unique_ptr<MediaPipeSingleViewDetector>(
        new MediaPipeSingleViewDetector(std::move(impl)));
}

bool MediaPipeSingleViewDetector::detect(
    const std::uint8_t* y8,
    int width,
    int height,
    int stride,
    std::int64_t timestamp_ns,
    std::vector<HandCandidate>* candidates,
    std::string* error) {
    if (error != nullptr) {
        error->clear();
    }
    // At least one variant has to exist; which one is a configuration choice
    // (`variant_mode`), not an error.
    if (!impl_ || (!impl_->raw.landmarker && !impl_->enhanced.landmarker) ||
        y8 == nullptr || candidates == nullptr || width <= 0 || height <= 0 ||
        timestamp_ns <= 0) {
        return set_error(error, "invalid MediaPipe hand input");
    }
    candidates->clear();

    impl_->last_report = VariantFrameReport{};
    impl_->last_report.raw_available = impl_->raw.landmarker != nullptr;
    impl_->last_report.enhanced_available =
        impl_->enhanced.landmarker != nullptr && impl_->clahe;

    const std::int64_t timestamp_ms = timestamp_ns / 1'000'000;
    // Both landmarkers share this clock (live-stream mode also requires it to
    // increase). A repeated timestamp has to be dropped once, not once per
    // variant.
    if (timestamp_ms <= impl_->previous_timestamp_ms) {
        return true;
    }
    impl_->previous_timestamp_ms = timestamp_ms;

    const bool have_raw_worker = impl_->raw.landmarker != nullptr;
    const bool have_enhanced_worker =
        impl_->enhanced.landmarker != nullptr && impl_->clahe;
    ViewDetection raw;
    ViewDetection enhanced;
    bool have_enhanced = false;

    if (!impl_->config.use_live_stream) {
        if (have_raw_worker &&
            !detect_with_variant(&impl_->raw, y8, width, height, stride,
                                 timestamp_ms, impl_->config, &raw, error)) {
            return false;
        }
        if (have_enhanced_worker) {
            // CLAHE needs a Mat; wrapping the caller's buffer avoids a copy,
            // and apply() writes into its own destination so the input stays
            // untouched.
            const cv::Mat gray(height, width, CV_8UC1,
                               const_cast<std::uint8_t*>(y8),
                               static_cast<std::size_t>(stride));
            cv::Mat bright;
            impl_->clahe->apply(gray, bright);
            if (!detect_with_variant(&impl_->enhanced, bright.data, bright.cols,
                                     bright.rows,
                                     static_cast<int>(bright.step), timestamp_ms,
                                     impl_->config, &enhanced, error)) {
                return false;
            }
            have_enhanced = true;
        }
    } else {
        // Submit every enabled variant before awaiting any: they live in
        // separate graphs, so the inferences run shoulder to shoulder instead
        // of one after the other. With a single-variant mode there is only one,
        // and this degrades to a plain submit/await pair.
        if (have_raw_worker &&
            !submit_variant(&impl_->raw, y8, width, height, stride,
                            timestamp_ms, error)) {
            return false;
        }
        int enhanced_width = 0;
        int enhanced_height = 0;
        if (have_enhanced_worker) {
            const cv::Mat gray(height, width, CV_8UC1,
                               const_cast<std::uint8_t*>(y8),
                               static_cast<std::size_t>(stride));
            cv::Mat bright;
            impl_->clahe->apply(gray, bright);
            enhanced_width = bright.cols;
            enhanced_height = bright.rows;
            // make_image copies, so `bright` may die when this block ends.
            if (!submit_variant(&impl_->enhanced, bright.data, bright.cols,
                                bright.rows, static_cast<int>(bright.step),
                                timestamp_ms, error)) {
                return false;
            }
        }
        if (have_raw_worker && !finish_variant(&impl_->raw, timestamp_ms,
                                               impl_->config.result_timeout_ms,
                                               impl_->config, width, height,
                                               &raw, error)) {
            return false;
        }
        if (have_enhanced_worker) {
            if (!finish_variant(&impl_->enhanced, timestamp_ms,
                                impl_->config.result_timeout_ms, impl_->config,
                                enhanced_width, enhanced_height, &enhanced,
                                error)) {
                return false;
            }
            have_enhanced = true;
        }
    }

    // Prefer the answer that agrees with the last frame; ties go to raw. Same
    // rule as tools/hand_tracking/detect.py`EyeDetector._pick`, and it needs the
    // same tie-break to stay comparable.
    const ViewDetection* winner = &raw;
    if (have_enhanced) {
        if (raw.candidates.empty() && !enhanced.candidates.empty()) {
            winner = &enhanced;
        } else if (!raw.candidates.empty() && !enhanced.candidates.empty() &&
                   impl_->has_last_index_tip) {
            const double raw_jump =
                (raw.index_tip_px - impl_->last_index_tip_px).norm();
            const double enhanced_jump =
                (enhanced.index_tip_px - impl_->last_index_tip_px).norm();
            if (enhanced_jump < raw_jump) {
                winner = &enhanced;
            }
        }
    }
    impl_->last_report.evaluated = true;
    impl_->last_report.raw_hit =
        have_raw_worker && !raw.candidates.empty();
    impl_->last_report.enhanced_hit =
        have_enhanced && !enhanced.candidates.empty();
    if (winner->has_index_tip) {
        impl_->last_index_tip_px = winner->index_tip_px;
        impl_->has_last_index_tip = true;
    }
    // Opt-in per-view dump (`HP_DEBUG_VARIANT=1`). This is what settled the
    // variant question on 2026-12-14: the two eyes want opposite variants, and
    // the only way to see that is to print what each one actually returned.
    // Cheap enough to keep -- one getenv per frame, nothing when unset.
    if (std::getenv("HP_DEBUG_VARIANT") != nullptr) {
        const auto conf = [](const ViewDetection& v) {
            return v.candidates.empty() ? 0.0 : v.candidates.front().confidence;
        };
        std::fprintf(stderr,
                     "[variant] ts=%lld raw=%s n=%zu conf=%.3f | enh=%s n=%zu "
                     "conf=%.3f -> %s\n",
                     static_cast<long long>(timestamp_ms),
                     have_raw_worker ? "yes" : "no", raw.candidates.size(),
                     conf(raw), have_enhanced ? "yes" : "no",
                     enhanced.candidates.size(), conf(enhanced),
                     winner == &enhanced ? "enh" : "raw");
    }
    *candidates = winner->candidates;
    return true;
}

bool MediaPipeSingleViewDetector::detect_in_region(
    const std::uint8_t* y8,
    int width,
    int height,
    int stride,
    const Eigen::Vector2d& centre_px,
    int size_px,
    std::vector<HandCandidate>* candidates,
    std::string* error) {
    if (error != nullptr) {
        error->clear();
    }
    if (!impl_ || y8 == nullptr || candidates == nullptr || width <= 0 ||
        height <= 0) {
        return false;
    }
    candidates->clear();
    const auto& config = impl_->config;
    if (!config.use_roi_retry) {
        return false;
    }

    // Built on first need, not at startup: a capture where both eyes always see
    // the hand never pays for the model load or the extra copy of the model.
    if (!impl_->zoom && !impl_->zoom_build_failed) {
        if (!impl_->model_asset) {
            impl_->zoom_build_failed = true;
        } else {
            auto options = std::make_unique<HandLandmarkerOptions>();
            options->base_options.model_asset_buffer =
                std::make_unique<std::string>(*impl_->model_asset);
            options->base_options.delegate =
                impl_->config.use_gpu
                    ? mediapipe::tasks::core::BaseOptions::GPU
                    : mediapipe::tasks::core::BaseOptions::CPU;
            // IMAGE mode ignores timestamps. The live-stream workers have
            // already consumed this frame's, and the graph rejects a repeat.
            options->running_mode = RunningMode::IMAGE;
            options->num_hands = config.max_hands;
            options->min_hand_detection_confidence =
                config.roi_min_detection_confidence;
            options->min_hand_presence_confidence =
                config.min_hand_presence_confidence;
            options->min_tracking_confidence = config.min_tracking_confidence;
            auto built = HandLandmarker::Create(std::move(options));
            if (!built.ok()) {
                impl_->zoom_build_failed = true;
            } else {
                impl_->zoom = std::move(built).value();
            }
        }
    }
    if (!impl_->zoom) {
        return false;
    }

    const int size = std::min({size_px, width, height});
    if (size <= 0) {
        return false;
    }
    const int x0 = std::clamp(
        static_cast<int>(std::lround(centre_px.x())) - size / 2, 0, width - size);
    const int y0 = std::clamp(
        static_cast<int>(std::lround(centre_px.y())) - size / 2, 0, height - size);

    std::vector<std::uint8_t> crop(static_cast<std::size_t>(size) *
                                   static_cast<std::size_t>(size));
    for (int row = 0; row < size; ++row) {
        std::memcpy(crop.data() + static_cast<std::size_t>(row) * size,
                    y8 + static_cast<std::size_t>(y0 + row) * stride + x0,
                    static_cast<std::size_t>(size));
    }

    ++impl_->roi_attempts;
    auto zoom_or = impl_->zoom->Detect(make_image(crop.data(), size, size, size));
    const auto take = [&](ViewDetection* view) {
        if (view->candidates.empty()) {
            return false;
        }
        // The crop is a window on the same pixels, so the answer only needs
        // translating back into frame coordinates. hand_scale_px is a difference
        // of two landmarks and is already in frame pixels.
        for (auto& candidate : view->candidates) {
            for (auto& point : candidate.landmarks_px) {
                point += Eigen::Vector2d(static_cast<double>(x0),
                                         static_cast<double>(y0));
            }
        }
        ++impl_->roi_hits;
        *candidates = std::move(view->candidates);
        return true;
    };
    if (zoom_or.ok()) {
        ViewDetection view;
        fill_view(zoom_or.value(), config, size, size, &view);
        if (take(&view)) {
            return true;
        }
    }
    // The crop is the same kind of image as the failing frame -- a dark hand on
    // an over-exposed desk -- so it fails in the same way. The CLAHE variant is
    // the one that carries these captures on the full-frame path, and the crop
    // gets it for the same reason. The unsharp pass on top is there because this
    // eye's fine detail measures a third of the other eye's: the silhouette is
    // real but soft, and a detector run on soft edges is what kept returning
    // nothing even with the hand filling the crop.
    if (impl_->clahe) {
        const cv::Mat gray(size, size, CV_8UC1, crop.data(),
                           static_cast<std::size_t>(size));
        cv::Mat bright;
        impl_->clahe->apply(gray, bright);
        cv::Mat soft;
        cv::GaussianBlur(bright, soft, cv::Size(0, 0), kZoomUnsharpSigma);
        cv::addWeighted(bright, 1.0 + kZoomUnsharpGain, soft, -kZoomUnsharpGain,
                        0.0, bright);
        auto bright_or = impl_->zoom->Detect(
            make_image(bright.data, bright.cols, bright.rows,
                       static_cast<int>(bright.step)));
        if (bright_or.ok()) {
            ViewDetection view;
            fill_view(bright_or.value(), config, bright.cols, bright.rows, &view);
            if (take(&view)) {
                return true;
            }
        }
    }
    return true;
}

std::uint64_t MediaPipeSingleViewDetector::roi_attempts() const {
    return impl_ ? impl_->roi_attempts : 0;
}

std::uint64_t MediaPipeSingleViewDetector::roi_hits() const {
    return impl_ ? impl_->roi_hits : 0;
}

VariantFrameReport MediaPipeSingleViewDetector::last_variant_report() const {
    return impl_ ? impl_->last_report : VariantFrameReport{};
}

void MediaPipeSingleViewDetector::lock_variant(
    MediaPipeHandDetectorConfig::VariantMode mode) {
    using VariantMode = MediaPipeHandDetectorConfig::VariantMode;
    if (!impl_ || mode == VariantMode::kBoth) {
        return;
    }
    // Each detect() call has already awaited its result, so no inference is
    // in flight when the losing worker is closed. The mutex/condition_variable
    // in StreamWorker stay in place (it is not movable); only the landmarker
    // goes away, which is what `detect()` checks for availability.
    const auto close_worker = [](StreamWorker& worker) {
        if (worker.landmarker) {
            (void)worker.landmarker->Close();
            worker.landmarker.reset();
        }
    };
    if (mode == VariantMode::kRawOnly) {
        close_worker(impl_->enhanced);
        impl_->clahe = cv::Ptr<cv::CLAHE>();
    } else if (mode == VariantMode::kClaheOnly) {
        close_worker(impl_->raw);
    }
    impl_->config.variant_mode = mode;
}

}  // namespace hand_pointer

// build-note: keep the C++ entry points exported for the probe.
