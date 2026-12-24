#pragma once

#include "ThereminMath.h"

#include <array>
#include <cstdint>
#include <string>

namespace theremin::core {

struct Point2f {
    float x = 0.0f;
    float y = 0.0f;
};

struct Point3f {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

struct RectF {
    float x1 = 0.0f;
    float y1 = 0.0f;
    float x2 = 0.0f;
    float y2 = 0.0f;

    float Width() const noexcept { return (x2 > x1) ? (x2 - x1) : 0.0f; }
    float Height() const noexcept { return (y2 > y1) ? (y2 - y1) : 0.0f; }
    float Area() const noexcept { return Width() * Height(); }
};

enum class TrackingBackend : int32_t {
    None = 0,
    OnnxDirectML = 1,
    OnnxCpu = 2,
    BuiltInCV = 3,
    MouseVirtual = 4
};

enum class TrackingModePreference : int32_t {
    AutoOnnxWithCvFallback = 0,
    OnnxOnly = 1,
    BuiltInCvOnly = 2,
    MousePractice = 3
};

enum class HandRole : int32_t {
    Unknown = 0,
    VolumeLeft = 1,
    PitchRight = 2
};

/// MediaPipe 21-point hand skeleton topology edges for HUD rendering.
constexpr std::array<std::pair<int, int>, 21> kHandSkeletonEdges = {{
    {0, 1}, {1, 2}, {2, 3}, {3, 4},       // Thumb
    {0, 5}, {5, 6}, {6, 7}, {7, 8},       // Index
    {5, 9}, {9, 10}, {10, 11}, {11, 12},  // Middle
    {9, 13}, {13, 14}, {14, 15}, {15, 16},// Ring
    {13, 17}, {17, 18}, {18, 19}, {19, 20},// Pinky
    {0, 17}                               // Palm base closure
}};

struct HandDetection {
    bool detected = false;
    bool hasSkeleton = false;
    std::array<Point3f, 21> landmarks{}; // Normalized [0, 1] in mirrored frame coordinates
    Point2f controlPoint{};              // Normalized [0, 1] active play point
    RectF boundingBox{};                 // Normalized [0, 1]
    float confidence = 0.0f;
    float handednessScore = 0.5f;        // 0 = left, 1 = right (model convention)
    HandRole role = HandRole::Unknown;
};

struct TrackingFrameResult {
    HandDetection volumeHand{};
    HandDetection pitchHand{};
    TrackingBackend activeBackend = TrackingBackend::None;
    double inferenceMs = 0.0;
    std::string statusText;
};

struct ThereminControlOutput {
    double normalizedPitch = 0.5;   // [0, 1], higher = closer to right pitch antenna
    double normalizedVolume = 0.0;  // [0, 1], higher = louder (hand raised above volume loop)
    bool pitchHandActive = false;
    bool volumeHandActive = false;
};

/// Maps raw hand detections into smoothed theremin pitch and volume controls.
/// Supports both classic Two-Hand mode (Left zone = Volume Y, Right zone = Pitch X)
/// and Single-Hand convenience mode (any detected hand X = Pitch, Y = Volume).
class HandThereminMapper {
public:
    HandThereminMapper() noexcept {
        m_pitchFilter.SetParameters(1.8, 0.06, 1.0);
        m_volumeFilter.SetParameters(2.0, 0.04, 1.0);
    }

    void SetSingleHandMode(bool singleHand) noexcept { m_singleHandMode = singleHand; }
    bool IsSingleHandMode() const noexcept { return m_singleHandMode; }

    /// Configures active play zone bounds in normalized mirrored camera space [0, 1].
    void SetPlayZones(float pitchMinX, float pitchMaxX, float volBottomY, float volTopY) noexcept {
        m_pitchMinX = ClampF(pitchMinX, 0.0f, 0.9f);
        m_pitchMaxX = ClampF(pitchMaxX, m_pitchMinX + 0.05f, 1.0f);
        m_volTopY = ClampF(volTopY, 0.0f, 0.9f);
        m_volBottomY = ClampF(volBottomY, m_volTopY + 0.05f, 1.0f);
    }

    void Reset() noexcept {
        m_pitchFilter.Reset();
        m_volumeFilter.Reset();
        m_lastPitch = 0.5;
        m_lastVolume = 0.0;
        m_pitchLostSec = 10.0;
        m_volumeLostSec = 10.0;
    }

    ThereminControlOutput Update(const TrackingFrameResult& frame, double dtSeconds) noexcept {
        const double dt = Clamp(dtSeconds, 0.001, 0.25);
        ThereminControlOutput out;

        if (m_singleHandMode) {
            const HandDetection* active = frame.pitchHand.detected
                ? &frame.pitchHand
                : (frame.volumeHand.detected ? &frame.volumeHand : nullptr);
            if (active != nullptr) {
                const double rawPitch = Clamp((active->controlPoint.x - 0.12) / 0.76, 0.0, 1.0);
                const double rawVol = Clamp((m_volBottomY - active->controlPoint.y) / (m_volBottomY - m_volTopY), 0.0, 1.0);
                m_lastPitch = Clamp(m_pitchFilter.Filter(rawPitch, dt), 0.0, 1.0);
                m_lastVolume = Clamp(m_volumeFilter.Filter(rawVol, dt), 0.0, 1.0);
                m_pitchLostSec = 0.0;
                m_volumeLostSec = 0.0;
                out.pitchHandActive = true;
                out.volumeHandActive = true;
            } else {
                m_pitchLostSec += dt;
                m_volumeLostSec += dt;
                out.pitchHandActive = (m_pitchLostSec < kDropoutHoldSeconds);
                out.volumeHandActive = (m_volumeLostSec < kDropoutHoldSeconds);
                if (m_pitchLostSec > kDropoutHoldSeconds) {
                    m_pitchFilter.Reset();
                }
                DecayVolumeOnLoss(dt);
            }
            out.normalizedPitch = m_lastPitch;
            out.normalizedVolume = m_lastVolume;
            return out;
        }

        // Classic Two-Hand Theremin mode:
        // Right hand controls pitch (closer to right antenna edge -> higher pitch)
        if (frame.pitchHand.detected) {
            const double rawPitch = Clamp(
                (static_cast<double>(frame.pitchHand.controlPoint.x) - m_pitchMinX) /
                    (m_pitchMaxX - m_pitchMinX),
                0.0,
                1.0);
            m_lastPitch = Clamp(m_pitchFilter.Filter(rawPitch, dt), 0.0, 1.0);
            m_pitchLostSec = 0.0;
            out.pitchHandActive = true;
        } else {
            m_pitchLostSec += dt;
            out.pitchHandActive = (m_pitchLostSec < kDropoutHoldSeconds);
            if (m_pitchLostSec > kDropoutHoldSeconds) {
                m_pitchFilter.Reset();
            }
        }

        // Left hand controls volume (higher hand above volume loop -> louder; lowered or absent -> quiet)
        if (frame.volumeHand.detected) {
            const double rawVol = Clamp(
                (m_volBottomY - static_cast<double>(frame.volumeHand.controlPoint.y)) /
                    (m_volBottomY - m_volTopY),
                0.0,
                1.0);
            m_lastVolume = Clamp(m_volumeFilter.Filter(rawVol, dt), 0.0, 1.0);
            m_volumeLostSec = 0.0;
            out.volumeHandActive = true;
        } else {
            m_volumeLostSec += dt;
            out.volumeHandActive = (m_volumeLostSec < kDropoutHoldSeconds);
            DecayVolumeOnLoss(dt);
        }

        out.normalizedPitch = m_lastPitch;
        out.normalizedVolume = m_lastVolume;
        return out;
    }

    /// Computes a stable theremin control point from 21 MediaPipe hand landmarks.
    /// Uses a weighted centroid of palm + index finger so fine finger gestures act like a real theremin.
    static Point2f ComputeControlPointFromLandmarks(const std::array<Point3f, 21>& lm) noexcept {
        // Blend wrist (0), index MCP (5), middle MCP (9), ring MCP (13), pinky MCP (17), and index tip (8)
        const float x = (lm[0].x * 0.12f + lm[5].x * 0.18f + lm[9].x * 0.22f +
                         lm[13].x * 0.12f + lm[17].x * 0.08f + lm[8].x * 0.28f);
        const float y = (lm[0].y * 0.12f + lm[5].y * 0.18f + lm[9].y * 0.22f +
                         lm[13].y * 0.12f + lm[17].y * 0.08f + lm[8].y * 0.28f);
        return {ClampF(x, 0.0f, 1.0f), ClampF(y, 0.0f, 1.0f)};
    }

private:
    static constexpr double kDropoutHoldSeconds = 0.18;

    void DecayVolumeOnLoss(double dt) noexcept {
        if (m_volumeLostSec > kDropoutHoldSeconds) {
            // Reset filter state so hand re-entry in the mute zone never spikes back toward prior loudness
            m_volumeFilter.Reset();
            // Smoothly fade out to zero over ~220 ms so brief dropouts never click
            const double decay = std::exp(-dt / 0.08);
            m_lastVolume *= decay;
            if (m_lastVolume < 0.002) {
                m_lastVolume = 0.0;
            }
        }
    }

    OneEuroFilter m_pitchFilter;
    OneEuroFilter m_volumeFilter;
    bool m_singleHandMode = false;
    float m_pitchMinX = 0.50f;
    float m_pitchMaxX = 0.93f;
    float m_volTopY = 0.12f;
    float m_volBottomY = 0.88f;
    double m_lastPitch = 0.5;
    double m_lastVolume = 0.0;
    double m_pitchLostSec = 10.0;
    double m_volumeLostSec = 10.0;
};

} // namespace theremin::core
