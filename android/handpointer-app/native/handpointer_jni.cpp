// JNI bridge for the P1-6 Android app.
//
// The app's UVC reader thread reassembles raw 615,680-byte CV10 frames in Java
// and hands them here. This file owns the exact same C++ pipeline the probe
// runs in `backend_smoke`: StereoUnpacker -> StereoHandBackend (both variants,
// P1-9 startup self-check with in-place lock) -> HandPairer (fisheye KB4, side
// policy kAny) -> OneEuro filters -> PinchStateMachine -> GestureStabilizer.
// It only computes per-frame state; cursor mapping, overlay drawing and touch
// injection live in Java.

#include <jni.h>

#include <android/log.h>

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include "cv10_metadata.h"
#include "hand_pointer/cv10_calibration_loader.h"
#include "hand_pointer/gesture_classifier.h"
#include "hand_pointer/gesture_stabilizer.h"
#include "hand_pointer/hand_backend.h"
#include "hand_pointer/hand_observation.h"
#include "hand_pointer/hand_pairer.h"
#include "hand_pointer/mediapipe_hand_backend.h"
#include "hand_pointer/one_euro_filter.h"
#include "hand_pointer/pinch_state_machine.h"
#include "hand_pointer/stereo_frame.h"
#include "hand_pointer/stereo_triangulator.h"
#include "hand_pointer/stereo_unpacker.h"
#include "hand_pointer/variant_self_check.h"

namespace {

constexpr const char* kTag = "HPPipeline";
constexpr int kSelfCheckFrames = 30;
constexpr std::chrono::milliseconds kSelfCheckMaxWindow{2000};
constexpr std::uint16_t kBrightExposureUs = 500;
constexpr int kOutSize = 24;

// out[] layout shared with NativeBridge.java.
enum OutIndex : int {
    kOutTracked = 0,
    kOutPressed = 1,
    kOutReleased = 2,
    kOutPinched = 3,
    kOutPalmX = 4,
    kOutPalmY = 5,
    kOutPalmZ = 6,
    kOutHasPalm = 7,
    kOutIndexX = 8,
    kOutIndexY = 9,
    kOutIndexZ = 10,
    kOutGestureRaw = 11,
    kOutGestureStable = 12,
    kOutGapMm = 13,
    kOutPalmLenMm = 14,
    kOutSelfCheck = 15,
    kOutAccepted = 16,
    kOutLeftMode = 17,
    kOutRightMode = 18,
    kOutProcessed = 19,
    // Raw wrist position in the left camera optical frame (metres), used by
    // the Monado hand module to build the aim ray per the frame contract.
    kOutWristX = 20,
    kOutWristY = 21,
    kOutWristZ = 22,
};

enum SelfCheckCode : int {
    kSelfPending = 0,
    kSelfActive = 1,
    kSelfLocked = 2,
    kSelfPartial = 3,
    kSelfKeepBoth = 4,
    kSelfUndetermined = 5,
};

/// MediaPipe keeps the pre-2026-12-23 single 3D ratio pinch gate.
///
/// PinchStateMachine's default dual-ratio gate (image-plane ratio AND 3D ratio)
/// was tuned on Mercury's depth noise. On the MediaPipe path an offline replay
/// of the L3 suite raised overlapping-hands false presses on clip 12 from 4 to
/// 9: the relaxed 3D bound lets overlapped fingers through. MediaPipe needs its
/// own thresholds re-tuned on device before switching; Mercury uses the dual
/// gate. See hand-pointer docs/l3-gate1-tune.md D.1.
hand_pointer::PinchConfig mediapipe_pinch_config() {
    hand_pointer::PinchConfig config;
    config.use_dual_ratio_gate = false;
    return config;
}

struct Pipeline {
    std::unique_ptr<hand_pointer::StereoHandBackend> backend;
    hand_pointer::MediaPipeSingleViewDetector* left_stats = nullptr;
    hand_pointer::MediaPipeSingleViewDetector* right_stats = nullptr;
    std::unique_ptr<hand_pointer::HandPairer> pairer;
    hand_pointer::OneEuroFilter3 wrist_filter;
    hand_pointer::OneEuroFilter3 index_filter;
    hand_pointer::OneEuroFilter3 thumb_filter;
    hand_pointer::OneEuroFilter3 palm_filter;
    hand_pointer::PinchStateMachine pinch{mediapipe_pinch_config()};
    hand_pointer::GestureStabilizer gesture_stabilizer;

    bool self_check_active = true;
    // True once the first probe window ended "undetermined" (no usable hand):
    // the window is restarted every ~2 s until a hand shows up and locks a
    // variant, instead of freezing kBoth (2x compute) for the session.
    bool self_check_retrying = false;
    hand_pointer::VariantTrialStats left_trial;
    hand_pointer::VariantTrialStats right_trial;
    int self_check_frames = 0;
    int self_check_rounds = 0;
    std::chrono::steady_clock::time_point started;
    int self_check_code = kSelfPending;
    hand_pointer::MediaPipeHandDetectorConfig::VariantMode left_mode =
        hand_pointer::MediaPipeHandDetectorConfig::VariantMode::kBoth;
    hand_pointer::MediaPipeHandDetectorConfig::VariantMode right_mode =
        hand_pointer::MediaPipeHandDetectorConfig::VariantMode::kBoth;

    int accepted = 0;
    int processed = 0;
    std::int64_t last_ts_ns = 0;
    bool pinched = false;
};

int mode_code(hand_pointer::MediaPipeHandDetectorConfig::VariantMode mode) {
    using V = hand_pointer::MediaPipeHandDetectorConfig::VariantMode;
    switch (mode) {
        case V::kBoth:
            return 0;
        case V::kClaheOnly:
            return 1;
        case V::kRawOnly:
            return 2;
    }
    return 0;
}

const char* mode_name(hand_pointer::MediaPipeHandDetectorConfig::VariantMode mode) {
    using V = hand_pointer::MediaPipeHandDetectorConfig::VariantMode;
    switch (mode) {
        case V::kBoth:
            return "both";
        case V::kClaheOnly:
            return "clahe";
        case V::kRawOnly:
            return "raw";
    }
    return "both";
}

void fill_common(Pipeline* p, float* out) {
    out[kOutPinched] = p->pinched ? 1.0F : 0.0F;
    out[kOutSelfCheck] = static_cast<float>(p->self_check_code);
    out[kOutAccepted] = static_cast<float>(p->accepted);
    out[kOutLeftMode] = static_cast<float>(mode_code(p->left_mode));
    out[kOutRightMode] = static_cast<float>(mode_code(p->right_mode));
    out[kOutProcessed] = static_cast<float>(p->processed);
}

int log_variant_lock(Pipeline* p, int window_ms) {
    const auto left_decision = hand_pointer::decide_variant(p->left_trial, true);
    const auto right_decision = hand_pointer::decide_variant(p->right_trial, false);
    using Kind = hand_pointer::VariantDecisionKind;
    using V = hand_pointer::MediaPipeHandDetectorConfig::VariantMode;
    const auto mode_for = [](Kind kind) -> V {
        switch (kind) {
            case Kind::kLockRaw:
                return V::kRawOnly;
            case Kind::kLockClahe:
                return V::kClaheOnly;
            default:
                return V::kBoth;
        }
    };
    const auto is_lock = [](Kind kind) {
        return kind == Kind::kLockRaw || kind == Kind::kLockClahe;
    };
    p->left_mode = mode_for(left_decision.kind);
    p->right_mode = mode_for(right_decision.kind);
    if (is_lock(left_decision.kind) && is_lock(right_decision.kind)) {
        p->self_check_code = kSelfLocked;
    } else if (is_lock(left_decision.kind) || is_lock(right_decision.kind)) {
        p->self_check_code = kSelfPartial;
    } else if (left_decision.kind == Kind::kKeepBoth ||
               right_decision.kind == Kind::kKeepBoth) {
        p->self_check_code = kSelfKeepBoth;
    } else {
        p->self_check_code = kSelfUndetermined;
    }
    const auto lock_started = std::chrono::steady_clock::now();
    p->left_stats->lock_variant(p->left_mode);
    p->right_stats->lock_variant(p->right_mode);
    const auto lock_ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - lock_started)
            .count();
    const bool legacy_match =
        p->left_mode == V::kRawOnly && p->right_mode == V::kClaheOnly;
    __android_log_print(
        ANDROID_LOG_INFO, kTag,
        "[variant-self-check] frames=%d window_ms=%d L(raw=%d clahe=%d both=%d cov_raw=%.3f "
        "cov_clahe=%.3f -> %s) R(raw=%d clahe=%d both=%d cov_raw=%.3f cov_clahe=%.3f -> %s) "
        "mode_L=%s mode_R=%s lock_ms=%lld status=%d legacy_match=%d round=%d",
        p->self_check_frames, window_ms, p->left_trial.raw_hits, p->left_trial.clahe_hits,
        p->left_trial.both_hits, left_decision.raw_coverage, left_decision.clahe_coverage,
        left_decision.kind_name(), p->right_trial.raw_hits, p->right_trial.clahe_hits,
        p->right_trial.both_hits, right_decision.raw_coverage, right_decision.clahe_coverage,
        right_decision.kind_name(), mode_name(p->left_mode), mode_name(p->right_mode),
        static_cast<long long>(lock_ms), p->self_check_code, legacy_match ? 1 : 0,
        p->self_check_rounds);
    return p->self_check_code;
}

std::string jstring_to_string(JNIEnv* env, jstring value) {
    if (value == nullptr) return {};
    const char* chars = env->GetStringUTFChars(value, nullptr);
    if (chars == nullptr) return {};
    std::string result(chars);
    env->ReleaseStringUTFChars(value, chars);
    return result;
}

bool read_file(const std::string& path, std::vector<std::uint8_t>* bytes) {
    std::ifstream input(path, std::ios::binary);
    if (!input) return false;
    bytes->assign(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
    return !bytes->empty();
}

}  // namespace

extern "C" JNIEXPORT jfloat JNICALL
Java_org_hvrg_handpointer_NativeBridge_nativeValidateCalibration(
    JNIEnv* env, jclass, jstring calibration_path) {
    const std::string path = jstring_to_string(env, calibration_path);
    std::vector<std::uint8_t> bytes;
    if (!read_file(path, &bytes)) {
        __android_log_print(ANDROID_LOG_WARN, kTag, "calibration validate: cannot read %s", path.c_str());
        return -1.0F;
    }
    std::string error;
    const auto calibration = hand_pointer::parse_cv10_locator_calibration(
        bytes.data(), bytes.size(), &error);
    if (!calibration.has_value()) {
        __android_log_print(ANDROID_LOG_WARN, kTag, "calibration validate failed: %s", error.c_str());
        return -2.0F;
    }
    const double baseline_m = calibration->right_translation_m.norm();
    if (!(baseline_m > 0.10 && baseline_m < 0.15)) {
        __android_log_print(ANDROID_LOG_WARN, kTag,
                            "calibration validate baseline implausible: %.5f m (expected ~0.1216)",
                            baseline_m);
        return -3.0F;
    }
    __android_log_print(ANDROID_LOG_INFO, kTag,
                        "calibration validate ok: bytes=%zu baseline=%.5f m (%s)",
                        bytes.size(), baseline_m, path.c_str());
    return static_cast<jfloat>(baseline_m);
}

extern "C" JNIEXPORT jlong JNICALL
Java_org_hvrg_handpointer_NativeBridge_nativeCreate(
    JNIEnv* env, jclass, jstring model_path, jstring calibration_path) {
    const std::string model = jstring_to_string(env, model_path);
    const std::string calibration_file = jstring_to_string(env, calibration_path);

    std::vector<std::uint8_t> calibration_bytes;
    if (!read_file(calibration_file, &calibration_bytes)) {
        __android_log_print(ANDROID_LOG_ERROR, kTag, "cannot read calibration %s",
                            calibration_file.c_str());
        return 0;
    }
    std::string error;
    const auto calibration = hand_pointer::parse_cv10_locator_calibration(
        calibration_bytes.data(), calibration_bytes.size(), &error);
    if (!calibration.has_value()) {
        __android_log_print(ANDROID_LOG_ERROR, kTag, "calibration failed: %s", error.c_str());
        return 0;
    }
    const double baseline_m = calibration->right_translation_m.norm();
    if (!(baseline_m > 0.10 && baseline_m < 0.15)) {
        __android_log_print(ANDROID_LOG_ERROR, kTag,
                            "calibration baseline implausible: %.5f m (expected ~0.1216)",
                            baseline_m);
        return 0;
    }
    __android_log_print(ANDROID_LOG_INFO, kTag,
                        "calibration ok: bytes=%zu baseline=%.5f m model=%s",
                        calibration_bytes.size(), baseline_m, model.c_str());

    hand_pointer::MediaPipeHandDetectorConfig config;
    config.model_path = model;
    config.swap_handedness = false;
    using VariantMode = hand_pointer::MediaPipeHandDetectorConfig::VariantMode;
    config.variant_mode = VariantMode::kBoth;
    config.use_live_stream = true;
    config.use_gpu = true;
    config.min_hand_detection_confidence = 0.5F;
    config.use_roi_retry = false;

    auto left = hand_pointer::MediaPipeSingleViewDetector::create(config, &error);
    if (!left) {
        __android_log_print(ANDROID_LOG_ERROR, kTag, "left detector failed: %s",
                            error.c_str());
        return 0;
    }
    auto right = hand_pointer::MediaPipeSingleViewDetector::create(config, &error);
    if (!right) {
        __android_log_print(ANDROID_LOG_ERROR, kTag, "right detector failed: %s",
                            error.c_str());
        return 0;
    }

    auto pipeline = std::make_unique<Pipeline>();
    pipeline->left_stats = left.get();
    pipeline->right_stats = right.get();
    pipeline->backend = std::make_unique<hand_pointer::StereoHandBackend>(
        std::move(left), std::move(right));
    hand_pointer::HandPairerConfig pairer_config;
    pairer_config.side_policy = hand_pointer::SidePolicy::kAny;
    pipeline->pairer = std::make_unique<hand_pointer::HandPairer>(
        hand_pointer::StereoTriangulator(*calibration,
                                         hand_pointer::StereoCameraModel::kFisheyeKb4, 12.0),
        pairer_config);
    pipeline->started = std::chrono::steady_clock::now();
    __android_log_print(ANDROID_LOG_INFO, kTag, "pipeline created");
    return reinterpret_cast<jlong>(pipeline.release());
}

extern "C" JNIEXPORT jint JNICALL
Java_org_hvrg_handpointer_NativeBridge_nativeProcess(
    JNIEnv* env, jclass, jlong handle, jbyteArray frame_array, jfloatArray out_array) {
    if (handle == 0 || frame_array == nullptr || out_array == nullptr) return -1;
    auto* p = reinterpret_cast<Pipeline*>(handle);
    if (env->GetArrayLength(out_array) < kOutSize) return -1;
    if (env->GetArrayLength(frame_array) !=
        static_cast<jsize>(hand_pointer::kRawStereoFrameBytes)) {
        return -1;
    }

    jfloat out[kOutSize];
    std::memset(out, 0, sizeof(out));
    fill_common(p, out);

    jbyte* frame = env->GetByteArrayElements(frame_array, nullptr);
    if (frame == nullptr) return -1;
    const auto* bytes = reinterpret_cast<const std::uint8_t*>(frame);

    const auto metadata = hand_pointer::parse_cv10_metadata(
        bytes + hand_pointer::kImagePlaneBytes * 2, hand_pointer::kMetadataBytes);
    if (!metadata.has_value()) {
        env->ReleaseByteArrayElements(frame_array, frame, JNI_ABORT);
        env->SetFloatArrayRegion(out_array, 0, kOutSize, out);
        return 0;
    }
    // Dark frames are IR illuminator flashes; the detector is only fed bright
    // frames, matching the probe's live path.
    if (metadata->exposure_us <= kBrightExposureUs) {
        env->ReleaseByteArrayElements(frame_array, frame, JNI_ABORT);
        env->SetFloatArrayRegion(out_array, 0, kOutSize, out);
        return 0;
    }

    std::int64_t ts_ns = metadata->device_timestamp_ns;
    // The module clock can restart if the camera drops off the bus; continue
    // on the new timeline instead of letting the detector see time go backwards.
    if (p->last_ts_ns != 0 && ts_ns < p->last_ts_ns - 1'000'000'000LL) {
        __android_log_print(ANDROID_LOG_WARN, kTag,
                            "device timestamp reset (%lld -> %lld); resetting filters",
                            static_cast<long long>(p->last_ts_ns),
                            static_cast<long long>(ts_ns));
        p->wrist_filter.reset();
        p->index_filter.reset();
        p->thumb_filter.reset();
        p->palm_filter.reset();
    }
    p->last_ts_ns = ts_ns;

    const auto unpacked = hand_pointer::StereoUnpacker::unpack(
        hand_pointer::RawStereoFrame{bytes, hand_pointer::kRawStereoFrameBytes});
    if (!unpacked.has_value()) {
        env->ReleaseByteArrayElements(frame_array, frame, JNI_ABORT);
        return -1;
    }
    hand_pointer::StereoImage image = *unpacked;
    image.device_timestamp_ns = ts_ns;
    image.frame_number = metadata->frame_number;
    env->ReleaseByteArrayElements(frame_array, frame, JNI_ABORT);

    std::vector<hand_pointer::HandCandidate> left_candidates;
    std::vector<hand_pointer::HandCandidate> right_candidates;
    std::string error;
    if (!p->backend->process(image, &left_candidates, &right_candidates, &error)) {
        __android_log_print(ANDROID_LOG_ERROR, kTag, "MediaPipe failed: %s", error.c_str());
        return -1;
    }
    ++p->processed;

    if (p->self_check_active) {
        const auto left_report = p->left_stats->last_variant_report();
        const auto right_report = p->right_stats->last_variant_report();
        if (left_report.evaluated) {
            p->left_trial.observe(left_report.raw_hit, left_report.enhanced_hit);
        }
        if (right_report.evaluated) {
            p->right_trial.observe(right_report.raw_hit, right_report.enhanced_hit);
        }
        ++p->self_check_frames;
        const auto now = std::chrono::steady_clock::now();
        const auto window_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                   now - p->started)
                                   .count();
        if (p->self_check_frames >= kSelfCheckFrames ||
            window_ms >= kSelfCheckMaxWindow.count()) {
            ++p->self_check_rounds;
            const int code = log_variant_lock(p, static_cast<int>(window_ms));
            if (code == kSelfUndetermined) {
                // No usable hand in this window (hand absent / too few
                // informative frames): keep kBoth for now, but do not freeze
                // it for the whole session. Start a fresh 30-frame / 2 s
                // window immediately; a hand entering later will lock here.
                // Nothing was closed by lock_variant(kBoth), so both variant
                // workers are still alive for the next window.
                p->left_trial = hand_pointer::VariantTrialStats{};
                p->right_trial = hand_pointer::VariantTrialStats{};
                p->self_check_frames = 0;
                p->started = now;
                p->self_check_retrying = true;
                p->self_check_code = kSelfUndetermined;
                __android_log_print(
                    ANDROID_LOG_INFO, kTag,
                    "[variant-self-check] retry round=%d window_ms=%d (no usable hand; next window)",
                    p->self_check_rounds, static_cast<int>(window_ms));
            } else {
                p->self_check_active = false;
                p->self_check_retrying = false;
            }
        } else if (!p->self_check_retrying) {
            p->self_check_code = kSelfActive;
        }
    }

    auto observation = p->pairer->pair_best(left_candidates, right_candidates, ts_ns);
    if (observation.has_value()) {
        ++p->accepted;
        observation->wrist.position_m = p->wrist_filter.filter(
            observation->wrist.position_m, observation->timestamp_ns);
        observation->index_tip.position_m = p->index_filter.filter(
            observation->index_tip.position_m, observation->timestamp_ns);
        observation->thumb_tip.position_m = p->thumb_filter.filter(
            observation->thumb_tip.position_m, observation->timestamp_ns);

        Eigen::Vector3d palm_center = Eigen::Vector3d::Zero();
        bool has_palm = false;
        const auto middle_mcp = static_cast<std::size_t>(
            hand_pointer::HandLandmarkIndex::kMiddleMcp);
        if (observation->landmark_measured[middle_mcp]) {
            palm_center = p->palm_filter.filter(
                0.5 * (observation->wrist.position_m +
                       observation->landmarks_m[middle_mcp].position_m),
                observation->timestamp_ns);
            has_palm = true;
        }

        const auto gesture_result = hand_pointer::classify_gesture(*observation);
        const auto gesture_decision = p->gesture_stabilizer.update(
            gesture_result, observation->timestamp_ns);
        const auto pinch_event = p->pinch.update(*observation);
        p->pinched = p->pinch.state() == hand_pointer::PinchState::kPinched;

        out[kOutTracked] = 1.0F;
        out[kOutPressed] = pinch_event.pressed ? 1.0F : 0.0F;
        out[kOutReleased] = pinch_event.released ? 1.0F : 0.0F;
        if (has_palm) {
            out[kOutPalmX] = static_cast<float>(palm_center.x());
            out[kOutPalmY] = static_cast<float>(palm_center.y());
            out[kOutPalmZ] = static_cast<float>(palm_center.z());
            out[kOutHasPalm] = 1.0F;
        } else {
            // Fall back to the index fingertip, same as the Unity cursor.
            out[kOutPalmX] = static_cast<float>(observation->index_tip.position_m.x());
            out[kOutPalmY] = static_cast<float>(observation->index_tip.position_m.y());
            out[kOutPalmZ] = static_cast<float>(observation->index_tip.position_m.z());
            out[kOutHasPalm] = 0.0F;
        }
        out[kOutIndexX] = static_cast<float>(observation->index_tip.position_m.x());
        out[kOutIndexY] = static_cast<float>(observation->index_tip.position_m.y());
        out[kOutIndexZ] = static_cast<float>(observation->index_tip.position_m.z());
        out[kOutWristX] = static_cast<float>(observation->wrist.position_m.x());
        out[kOutWristY] = static_cast<float>(observation->wrist.position_m.y());
        out[kOutWristZ] = static_cast<float>(observation->wrist.position_m.z());
        out[kOutGestureRaw] = static_cast<float>(static_cast<int>(gesture_result.gesture));
        out[kOutGestureStable] = static_cast<float>(static_cast<int>(gesture_decision.gesture));
        out[kOutGapMm] = static_cast<float>(
            (observation->index_tip.position_m - observation->thumb_tip.position_m).norm() * 1000.0);
        out[kOutPalmLenMm] =
            static_cast<float>(observation->quality.palm_length_m * 1000.0);
    } else {
        p->wrist_filter.reset();
        p->index_filter.reset();
        p->thumb_filter.reset();
        p->palm_filter.reset();
        auto missing = hand_pointer::HandObservation{};
        missing.timestamp_ns = ts_ns;
        const auto pinch_event = p->pinch.update(missing);
        p->gesture_stabilizer.update_missing(ts_ns);
        p->pinched = p->pinch.state() == hand_pointer::PinchState::kPinched;
        out[kOutPressed] = pinch_event.pressed ? 1.0F : 0.0F;
        out[kOutReleased] = pinch_event.released ? 1.0F : 0.0F;
    }
    fill_common(p, out);
    env->SetFloatArrayRegion(out_array, 0, kOutSize, out);
    return 1;
}

extern "C" JNIEXPORT void JNICALL
Java_org_hvrg_handpointer_NativeBridge_nativeDestroy(JNIEnv*, jclass, jlong handle) {
    if (handle == 0) return;
    delete reinterpret_cast<Pipeline*>(handle);
}
