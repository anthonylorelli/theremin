#pragma once

#include "../core/FallbackCvHandTracker.h"
#include "../core/HandTrackingTypes.h"
#include "../core/ImageOps.h"

#include <onnxruntime_cxx_api.h>

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace theremin::app {

/// Hybrid MediaPipe ONNX Runtime (DirectML GPU -> CPU) + Built-in CV fallback hand tracker.
/// Automatically loads OpenCV Zoo MediaPipe Palm Detection & Hand Pose Estimation ONNX models
/// if available on disk; otherwise falls back cleanly to `FallbackCvHandTracker`.
class OnnxHandTracker {
public:
    static constexpr const wchar_t* kPalmModelFilename = L"palm_detection_mediapipe_2023feb.onnx";
    static constexpr const wchar_t* kHandModelFilename = L"handpose_estimation_mediapipe_2023feb.onnx";

    OnnxHandTracker();
    ~OnnxHandTracker() = default;

    /// Searches standard model directories and attempts to initialize ONNX Runtime sessions
    /// (DirectML GPU preferred, automatic CPU fallback).
    bool LoadModels(const std::filesystem::path& optionalModelsDir = {});

    bool IsOnnxReady() const noexcept { return m_onnxReady.load(std::memory_order_acquire); }
    bool IsUsingDirectML() const noexcept { return m_usingDirectML.load(std::memory_order_acquire); }
    std::string GetModelStatusSummary() const;

    /// Requests background calibration on the built-in CV fallback tracker.
    void RequestCvBackgroundCalibration();
    void ClearCvBackgroundCalibration();

    /// Tracks up to two hands (Volume/Left and Pitch/Right) in a horizontally mirrored BGRA8 frame.
    theremin::core::TrackingFrameResult ProcessFrame(
        const uint8_t* mirroredBgra,
        int width,
        int height,
        int strideBytes,
        theremin::core::TrackingModePreference preference);

private:
    struct ModelIoInfo {
        std::string inputName;
        std::vector<std::string> outputNames;
        theremin::core::TensorLayout layout = theremin::core::TensorLayout::NHWC;
        int inputHeight = 192;
        int inputWidth = 192;
    };

    bool TryCreateSession(
        const std::filesystem::path& modelPath,
        int defaultInputSize,
        bool tryDirectML,
        std::unique_ptr<Ort::Session>& outSession,
        ModelIoInfo& outIo,
        bool& outUsedDirectML);

    static ModelIoInfo InspectSessionIo(const Ort::Session& session, int defaultSize);
    static std::filesystem::path FindModelsDirectory(const std::filesystem::path& preferredDir);

    theremin::core::TrackingFrameResult RunOnnxPipeline(
        const uint8_t* mirroredBgra,
        int width,
        int height,
        int strideBytes);

    mutable std::mutex m_mutex;
    std::mutex m_loadMutex;
    Ort::Env m_env;
    Ort::MemoryInfo m_cpuMemInfo;
    std::unique_ptr<Ort::Session> m_palmSession;
    std::unique_ptr<Ort::Session> m_handSession;
    ModelIoInfo m_palmIo{};
    ModelIoInfo m_handIo{};

    std::vector<theremin::core::Point2f> m_palmAnchors;
    std::vector<float> m_palmInputBuffer;
    std::vector<float> m_handInputBuffer;

    theremin::core::FallbackCvHandTracker m_cvFallback;

    std::atomic<bool> m_onnxReady{ false };
    std::atomic<bool> m_usingDirectML{ false };
    std::string m_modelStatus = "ONNX models not loaded (using Built-in CV fallback)";
};

} // namespace theremin::app
