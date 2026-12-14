#pragma once

#include "HandTrackingTypes.h"

#include <cstdint>
#include <vector>

namespace theremin::core {

/// Zero-dependency pure C++ computer-vision hand tracker.
/// Used automatically when ONNX MediaPipe models are not present, or when the user selects
/// "Built-in CV" mode. Combines YCbCr skin likelihood, motion energy, optional background
/// subtraction, and spatial density clustering across the Left (Volume) and Right (Pitch) play zones.
class FallbackCvHandTracker {
public:
    static constexpr int kWorkW = 160;
    static constexpr int kWorkH = 120;

    FallbackCvHandTracker();

    /// Requests that the next incoming frame be captured as the static background reference
    /// (best done with hands outside the left/right play zones).
    void RequestBackgroundCalibration() noexcept;

    /// Clears any previously captured background reference frame.
    void ClearBackgroundCalibration() noexcept;

    bool HasBackgroundCalibration() const noexcept { return m_hasBackground; }

    /// Processes a horizontally-mirrored BGRA8 webcam frame and returns tracked Left/Right hands.
    TrackingFrameResult ProcessFrame(
        const uint8_t* mirroredBgra,
        int width,
        int height,
        int strideBytes);

private:
    struct ZoneResult {
        HandDetection detection;
    };

    void DownsampleToRgb(
        const uint8_t* bgra,
        int width,
        int height,
        int strideBytes);

    ZoneResult DetectInZone(
        float minNormX,
        float maxNormX,
        float minNormY,
        float maxNormY,
        HandRole role) const;

    static float ComputeSkinScore(uint8_t r, uint8_t g, uint8_t b) noexcept;

    std::vector<uint8_t> m_currRgb;       // kWorkW * kWorkH * 3
    std::vector<uint8_t> m_prevRgb;       // kWorkW * kWorkH * 3
    std::vector<uint8_t> m_backgroundRgb; // kWorkW * kWorkH * 3
    std::vector<float> m_weightMap;       // kWorkW * kWorkH
    bool m_hasPrevFrame = false;
    bool m_hasBackground = false;
    bool m_calibrateNext = false;
};

} // namespace theremin::core
