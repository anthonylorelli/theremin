#include "pch.h"
#include "OnnxHandTracker.h"

#include <dml_provider_factory.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <filesystem>

namespace theremin::app {

using namespace theremin::core;

namespace {

std::filesystem::path GetExecutableDirectory() {
    wchar_t pathBuf[MAX_PATH]{};
    const DWORD len = ::GetModuleFileNameW(nullptr, pathBuf, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) {
        return std::filesystem::current_path();
    }
    return std::filesystem::path(pathBuf).parent_path();
}

} // namespace

OnnxHandTracker::OnnxHandTracker()
    : m_env(ORT_LOGGING_LEVEL_WARNING, "ThereminHandTracker"),
      m_cpuMemInfo(Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault)),
      m_palmAnchors(GenerateMediaPipePalmAnchors()) {}

std::filesystem::path OnnxHandTracker::FindModelsDirectory(const std::filesystem::path& preferredDir) {
    std::vector<std::filesystem::path> candidates;
    if (!preferredDir.empty()) {
        candidates.push_back(preferredDir);
    }

    const auto exeDir = GetExecutableDirectory();
    candidates.push_back(exeDir / L"models");
    candidates.push_back(std::filesystem::current_path() / L"models");

    // Walk up several parent directories to support running directly from VS build output folders
    auto probe = exeDir;
    for (int depth = 0; depth < 5; ++depth) {
        if (!probe.has_parent_path() || probe == probe.parent_path()) {
            break;
        }
        probe = probe.parent_path();
        candidates.push_back(probe / L"models");
    }

    for (const auto& dir : candidates) {
        std::error_code ec;
        if (std::filesystem::exists(dir / kPalmModelFilename, ec) &&
            std::filesystem::exists(dir / kHandModelFilename, ec)) {
            return dir;
        }
    }
    return {};
}

OnnxHandTracker::ModelIoInfo OnnxHandTracker::InspectSessionIo(const Ort::Session& session, int defaultSize) {
    ModelIoInfo info;
    info.inputWidth = defaultSize;
    info.inputHeight = defaultSize;

    Ort::AllocatorWithDefaultOptions allocator;
    if (session.GetInputCount() > 0) {
        auto inName = session.GetInputNameAllocated(0, allocator);
        info.inputName = inName.get();

        const auto shape = session.GetInputTypeInfo(0).GetTensorTypeAndShapeInfo().GetShape();
        if (shape.size() == 4) {
            if (shape[1] == 3) {
                info.layout = TensorLayout::NCHW;
                if (shape[2] > 0) info.inputHeight = static_cast<int>(shape[2]);
                if (shape[3] > 0) info.inputWidth = static_cast<int>(shape[3]);
            } else {
                info.layout = TensorLayout::NHWC;
                if (shape[1] > 0) info.inputHeight = static_cast<int>(shape[1]);
                if (shape[2] > 0) info.inputWidth = static_cast<int>(shape[2]);
            }
        }
    }

    const size_t outCount = session.GetOutputCount();
    info.outputNames.reserve(outCount);
    for (size_t i = 0; i < outCount; ++i) {
        auto outName = session.GetOutputNameAllocated(i, allocator);
        info.outputNames.emplace_back(outName.get());
    }
    return info;
}

bool OnnxHandTracker::TryCreateSession(
    const std::filesystem::path& modelPath,
    int defaultInputSize,
    bool tryDirectML,
    std::unique_ptr<Ort::Session>& outSession,
    ModelIoInfo& outIo,
    bool& outUsedDirectML) {
    outUsedDirectML = false;
    const std::wstring wpath = modelPath.wstring();

    if (tryDirectML) {
        try {
            Ort::SessionOptions dmlOptions;
            dmlOptions.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
            // Required by ONNX Runtime DirectML Execution Provider
            dmlOptions.SetExecutionMode(ExecutionMode::ORT_SEQUENTIAL);
            dmlOptions.DisableMemPattern();

            const OrtApi& ortApi = Ort::GetApi();
            const OrtDmlApi* dmlApi = nullptr;
            OrtStatus* epStatus = ortApi.GetExecutionProviderApi(
                "DML",
                ORT_API_VERSION,
                reinterpret_cast<const void**>(&dmlApi));

            if (epStatus == nullptr && dmlApi != nullptr) {
                OrtStatus* appendStatus = dmlApi->SessionOptionsAppendExecutionProvider_DML(dmlOptions, 0);
                if (appendStatus == nullptr) {
                    outSession = std::make_unique<Ort::Session>(m_env, wpath.c_str(), dmlOptions);
                    outIo = InspectSessionIo(*outSession, defaultInputSize);
                    outUsedDirectML = true;
                    return true;
                }
                ortApi.ReleaseStatus(appendStatus);
            } else if (epStatus != nullptr) {
                ortApi.ReleaseStatus(epStatus);
            }
        } catch (...) {
            // Fall through cleanly to CPU execution provider
            outSession.reset();
        }
    }

    try {
        Ort::SessionOptions cpuOptions;
        cpuOptions.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
        cpuOptions.SetIntraOpNumThreads(4);
        outSession = std::make_unique<Ort::Session>(m_env, wpath.c_str(), cpuOptions);
        outIo = InspectSessionIo(*outSession, defaultInputSize);
        outUsedDirectML = false;
        return true;
    } catch (...) {
        outSession.reset();
        return false;
    }
}

bool OnnxHandTracker::LoadModels(const std::filesystem::path& optionalModelsDir) {
    std::lock_guard<std::mutex> loadLock(m_loadMutex);

    // Search disk and build/compile ONNX + DirectML sessions without holding m_mutex
    // so camera frame callbacks and window shutdown never block on disk I/O or shader compile.
    const auto modelsDir = FindModelsDirectory(optionalModelsDir);
    if (modelsDir.empty()) {
        std::unique_ptr<Ort::Session> oldPalm;
        std::unique_ptr<Ort::Session> oldHand;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            oldPalm = std::move(m_palmSession);
            oldHand = std::move(m_handSession);
            m_onnxReady.store(false, std::memory_order_release);
            m_usingDirectML.store(false, std::memory_order_release);
            m_modelStatus = "ONNX models not found in models/ (run scripts\\Download-Models.ps1); using Built-in CV fallback";
        }
        return false;
    }

    std::unique_ptr<Ort::Session> localPalm;
    std::unique_ptr<Ort::Session> localHand;
    ModelIoInfo localPalmIo{};
    ModelIoInfo localHandIo{};
    bool palmDml = false;
    bool handDml = false;
    const bool palmOk = TryCreateSession(modelsDir / kPalmModelFilename, 192, true, localPalm, localPalmIo, palmDml);
    const bool handOk = TryCreateSession(modelsDir / kHandModelFilename, 224, true, localHand, localHandIo, handDml);

    std::unique_ptr<Ort::Session> oldPalm;
    std::unique_ptr<Ort::Session> oldHand;
    if (!palmOk || !handOk) {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            oldPalm = std::move(m_palmSession);
            oldHand = std::move(m_handSession);
            m_onnxReady.store(false, std::memory_order_release);
            m_usingDirectML.store(false, std::memory_order_release);
            m_modelStatus = "Failed to initialize ONNX Runtime sessions; using Built-in CV fallback";
        }
        return false;
    }

    const bool usingDml = (palmDml && handDml);
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        oldPalm = std::move(m_palmSession);
        oldHand = std::move(m_handSession);
        m_palmSession = std::move(localPalm);
        m_handSession = std::move(localHand);
        m_palmIo = std::move(localPalmIo);
        m_handIo = std::move(localHandIo);
        m_onnxReady.store(true, std::memory_order_release);
        m_usingDirectML.store(usingDml, std::memory_order_release);
        m_modelStatus = usingDml
            ? "ONNX Runtime DirectML GPU (MediaPipe 21-pt)"
            : "ONNX Runtime CPU (MediaPipe 21-pt)";
    }
    return true;
}

std::string OnnxHandTracker::GetModelStatusSummary() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_modelStatus;
}

void OnnxHandTracker::RequestCvBackgroundCalibration() {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_cvFallback.RequestBackgroundCalibration();
}

void OnnxHandTracker::ClearCvBackgroundCalibration() {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_cvFallback.ClearBackgroundCalibration();
}

TrackingFrameResult OnnxHandTracker::RunOnnxPipeline(
    const uint8_t* mirroredBgra,
    int width,
    int height,
    int strideBytes) {
    const auto start = std::chrono::steady_clock::now();

    TrackingFrameResult result;
    result.activeBackend = m_usingDirectML.load(std::memory_order_acquire)
        ? TrackingBackend::OnnxDirectML
        : TrackingBackend::OnnxCpu;
    result.statusText = m_modelStatus;

    try {
        // Stage 1: MediaPipe Palm Detection (192x192)
        const int palmSize = m_palmIo.inputWidth;
        const LetterboxMeta letterbox = PreprocessBgraToPalmTensor(
            mirroredBgra, width, height, strideBytes, palmSize, m_palmIo.layout, m_palmInputBuffer);
        if (m_palmInputBuffer.empty()) {
            result.statusText = "ONNX palm preprocessing skipped (invalid frame or model input size)";
            const auto end = std::chrono::steady_clock::now();
            result.inferenceMs = std::chrono::duration<double, std::milli>(end - start).count();
            return result;
        }

        std::array<int64_t, 4> palmInputShape = (m_palmIo.layout == TensorLayout::NHWC)
            ? std::array<int64_t, 4>{1, palmSize, palmSize, 3}
            : std::array<int64_t, 4>{1, 3, palmSize, palmSize};

        Ort::Value palmInputTensor = Ort::Value::CreateTensor<float>(
            m_cpuMemInfo,
            m_palmInputBuffer.data(),
            m_palmInputBuffer.size(),
            palmInputShape.data(),
            palmInputShape.size());

        const char* palmInNames[] = { m_palmIo.inputName.c_str() };
        std::vector<const char*> palmOutNames;
        palmOutNames.reserve(m_palmIo.outputNames.size());
        for (const auto& name : m_palmIo.outputNames) {
            palmOutNames.push_back(name.c_str());
        }
        auto palmOutputs = m_palmSession->Run(
            Ort::RunOptions{nullptr},
            palmInNames,
            &palmInputTensor,
            1,
            palmOutNames.data(),
            palmOutNames.size());

        // Identify float32 regressors [1, 2016, 18] and scores [1, 2016, 1] with exact size validation
        const float* regressors = nullptr;
        const float* scores = nullptr;
        for (const auto& outVal : palmOutputs) {
            if (!outVal.IsTensor()) {
                continue;
            }
            const auto typeInfo = outVal.GetTensorTypeAndShapeInfo();
            if (typeInfo.GetElementType() != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT) {
                continue;
            }
            const auto shape = typeInfo.GetShape();
            const size_t total = typeInfo.GetElementCount();
            if (regressors == nullptr &&
                total == m_palmAnchors.size() * 18 &&
                (shape.empty() || shape.back() == 18)) {
                regressors = outVal.GetTensorData<float>();
            } else if (scores == nullptr &&
                       total == m_palmAnchors.size() &&
                       (shape.empty() || shape.back() == 1 ||
                        shape.back() == static_cast<int64_t>(m_palmAnchors.size()))) {
                scores = outVal.GetTensorData<float>();
            }
        }

        if (regressors == nullptr || scores == nullptr) {
            result.statusText = "ONNX palm model output mismatch (expected float32 2016-anchor MediaPipe tensors)";
            const auto end = std::chrono::steady_clock::now();
            result.inferenceMs = std::chrono::duration<double, std::milli>(end - start).count();
            return result;
        }

        const auto palms = DecodeMediaPipePalms(regressors, scores, m_palmAnchors, letterbox, 0.52f, 0.30f, 2);

        // Stage 2: MediaPipe Hand Landmark Regression (224x224) for each detected palm
        std::vector<HandDetection> hands;
        hands.reserve(palms.size());

        const int handSize = m_handIo.inputWidth;
        std::array<int64_t, 4> handInputShape = (m_handIo.layout == TensorLayout::NHWC)
            ? std::array<int64_t, 4>{1, handSize, handSize, 3}
            : std::array<int64_t, 4>{1, 3, handSize, handSize};

        const char* handInNames[] = { m_handIo.inputName.c_str() };
        std::vector<const char*> handOutNames;
        handOutNames.reserve(m_handIo.outputNames.size());
        for (const auto& name : m_handIo.outputNames) {
            handOutNames.push_back(name.c_str());
        }

        for (const auto& palm : palms) {
            const HandCropTransform crop = ComputeHandCropFromPalm(palm, handSize);
            WarpHandCropToTensor(
                mirroredBgra, width, height, strideBytes, crop, m_handIo.layout, m_handInputBuffer);
            if (m_handInputBuffer.empty()) {
                continue;
            }

            Ort::Value handInputTensor = Ort::Value::CreateTensor<float>(
                m_cpuMemInfo,
                m_handInputBuffer.data(),
                m_handInputBuffer.size(),
                handInputShape.data(),
                handInputShape.size());

            auto handOutputs = m_handSession->Run(
                Ort::RunOptions{nullptr},
                handInNames,
                &handInputTensor,
                1,
                handOutNames.data(),
                handOutNames.size());

            // OpenCV Zoo handpose_estimation_mediapipe_2023feb.onnx outputs in order:
            // [0] screen landmarks (1, 63), [1] presence confidence (1, 1),
            // [2] handedness (1, 1),        [3] world landmarks (1, 63)
            if (handOutputs.size() >= 3) {
                const float* lm63 = nullptr;
                float presenceScore = 0.0f;
                float handednessScore = 0.5f;

                int count63 = 0;
                int count1 = 0;
                for (const auto& outVal : handOutputs) {
                    if (!outVal.IsTensor()) {
                        continue;
                    }
                    const auto typeInfo = outVal.GetTensorTypeAndShapeInfo();
                    if (typeInfo.GetElementType() != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT) {
                        continue;
                    }
                    const size_t elems = typeInfo.GetElementCount();
                    if (elems == 63) {
                        if (count63 == 0) {
                            lm63 = outVal.GetTensorData<float>();
                        }
                        ++count63;
                    } else if (elems == 1) {
                        const float v = outVal.GetTensorData<float>()[0];
                        if (count1 == 0) {
                            presenceScore = v;
                        } else if (count1 == 1) {
                            handednessScore = v;
                        }
                        ++count1;
                    }
                }

                if (lm63 != nullptr && std::isfinite(presenceScore) && presenceScore >= 0.45f) {
                    HandDetection decoded = DecodeMediaPipeHandLandmarks(
                        lm63, presenceScore, handednessScore, crop, width, height);
                    if (decoded.detected) {
                        hands.push_back(std::move(decoded));
                    }
                }
            }
        }

        AssignHandsToThereminSlots(hands, result.volumeHand, result.pitchHand);
    } catch (const Ort::Exception& ex) {
        result.statusText = std::string("ONNX inference error: ") + ex.what();
    } catch (const std::exception& ex) {
        result.statusText = std::string("ONNX pipeline error: ") + ex.what();
    }

    const auto end = std::chrono::steady_clock::now();
    result.inferenceMs = std::chrono::duration<double, std::milli>(end - start).count();
    return result;
}

TrackingFrameResult OnnxHandTracker::ProcessFrame(
    const uint8_t* mirroredBgra,
    int width,
    int height,
    int strideBytes,
    TrackingModePreference preference) {
    std::lock_guard<std::mutex> lock(m_mutex);

    if (preference == TrackingModePreference::BuiltInCvOnly) {
        return m_cvFallback.ProcessFrame(mirroredBgra, width, height, strideBytes);
    }

    if (preference == TrackingModePreference::OnnxOnly) {
        if (!m_onnxReady.load(std::memory_order_acquire)) {
            TrackingFrameResult res;
            res.activeBackend = TrackingBackend::None;
            res.statusText = "ONNX models missing — run scripts\\Download-Models.ps1 or switch to Auto/Built-in CV";
            return res;
        }
        return RunOnnxPipeline(mirroredBgra, width, height, strideBytes);
    }

    // AutoOnnxWithCvFallback
    if (m_onnxReady.load(std::memory_order_acquire)) {
        return RunOnnxPipeline(mirroredBgra, width, height, strideBytes);
    }
    return m_cvFallback.ProcessFrame(mirroredBgra, width, height, strideBytes);
}

} // namespace theremin::app
