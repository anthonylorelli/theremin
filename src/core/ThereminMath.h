#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

namespace theremin::core {

constexpr double kPi = 3.14159265358979323846;
constexpr double kTwoPi = 6.28318530717958647692;

enum class WaveformType : int32_t {
    ClassicTheremin = 0,
    PureSine = 1,
    WarmTriangle = 2,
    CelloSaw = 3,
    EtherealPad = 4
};

enum class ScaleType : int32_t {
    Continuous = 0,
    Chromatic = 1,
    Major = 2,
    NaturalMinor = 3,
    PentatonicMajor = 4,
    PentatonicMinor = 5,
    Blues = 6,
    Dorian = 7,
    WholeTone = 8
};

struct NoteInfo {
    int midiNote = 69;       // Nearest MIDI note (A4 = 69)
    double cents = 0.0;      // Deviation from nearest semitone [-50, +50]
    double exactMidi = 69.0; // Continuous MIDI note value
    std::string name = "A4"; // e.g., "C#4", "A4"
};

inline double Clamp(double value, double lo, double hi) noexcept {
    if (std::isnan(value)) {
        return lo;
    }
    return (value < lo) ? lo : ((value > hi) ? hi : value);
}

inline float ClampF(float value, float lo, float hi) noexcept {
    if (std::isnan(value)) {
        return lo;
    }
    return (value < lo) ? lo : ((value > hi) ? hi : value);
}

/// Converts a normalized pitch control [0, 1] exponentially to [minFreqHz, maxFreqHz].
/// Exponential mapping matches human pitch perception (equal distance = equal musical interval).
inline double NormalizedPitchToFrequency(double normalizedPitch, double minFreqHz, double maxFreqHz) noexcept {
    const double t = Clamp(normalizedPitch, 0.0, 1.0);
    const double safeMin = (std::isfinite(minFreqHz) && minFreqHz > 20.0) ? minFreqHz : 20.0;
    const double safeMax = (std::isfinite(maxFreqHz) && maxFreqHz > safeMin + 1.0) ? maxFreqHz : (safeMin + 1.0);
    return safeMin * std::pow(safeMax / safeMin, t);
}

/// Inverse of NormalizedPitchToFrequency: maps frequency back to [0, 1].
inline double FrequencyToNormalizedPitch(double freqHz, double minFreqHz, double maxFreqHz) noexcept {
    const double safeMin = (std::isfinite(minFreqHz) && minFreqHz > 20.0) ? minFreqHz : 20.0;
    const double safeMax = (std::isfinite(maxFreqHz) && maxFreqHz > safeMin + 1.0) ? maxFreqHz : (safeMin + 1.0);
    const double safeFreq = Clamp(freqHz, safeMin, safeMax);
    return std::log(safeFreq / safeMin) / std::log(safeMax / safeMin);
}

/// Converts normalized volume hand height [0, 1] to perceptual amplitude gain [0, 1].
/// Includes a small bottom mute deadzone (< 0.06) so lowering the left hand silences cleanly.
inline double NormalizedVolumeToGain(double normalizedVolume) noexcept {
    constexpr double kDeadzone = 0.06;
    const double v = Clamp(normalizedVolume, 0.0, 1.0);
    if (v <= kDeadzone) {
        return 0.0;
    }
    const double scaled = (v - kDeadzone) / (1.0 - kDeadzone);
    // Smooth perceptual curve (squared-cubic blend for expressive swells)
    return scaled * scaled * (0.55 + 0.45 * scaled);
}

inline double FrequencyToMidi(double freqHz) noexcept {
    const double safeFreq = (std::isfinite(freqHz) && freqHz > 1.0) ? freqHz : 1.0;
    return 69.0 + 12.0 * std::log2(safeFreq / 440.0);
}

inline double MidiToFrequency(double midiNote) noexcept {
    const double safeMidi = std::isfinite(midiNote) ? midiNote : 69.0;
    return 440.0 * std::pow(2.0, (safeMidi - 69.0) / 12.0);
}

/// Returns a 12-bit mask of active pitch classes (bit 0 = root, ..., bit 11 = major 7th) for a scale.
inline uint16_t GetScaleBitmask(ScaleType scale) noexcept {
    switch (scale) {
        case ScaleType::Continuous:
        case ScaleType::Chromatic:
            return 0b111111111111; // All 12 semitones
        case ScaleType::Major:
            return (1u << 0) | (1u << 2) | (1u << 4) | (1u << 5) | (1u << 7) | (1u << 9) | (1u << 11);
        case ScaleType::NaturalMinor:
            return (1u << 0) | (1u << 2) | (1u << 3) | (1u << 5) | (1u << 7) | (1u << 8) | (1u << 10);
        case ScaleType::PentatonicMajor:
            return (1u << 0) | (1u << 2) | (1u << 4) | (1u << 7) | (1u << 9);
        case ScaleType::PentatonicMinor:
            return (1u << 0) | (1u << 3) | (1u << 5) | (1u << 7) | (1u << 10);
        case ScaleType::Blues:
            return (1u << 0) | (1u << 3) | (1u << 5) | (1u << 6) | (1u << 7) | (1u << 10);
        case ScaleType::Dorian:
            return (1u << 0) | (1u << 2) | (1u << 3) | (1u << 5) | (1u << 7) | (1u << 9) | (1u << 10);
        case ScaleType::WholeTone:
            return (1u << 0) | (1u << 2) | (1u << 4) | (1u << 6) | (1u << 8) | (1u << 10);
        default:
            return 0b111111111111;
    }
}

/// Finds the nearest MIDI note belonging to `scale` rooted at `rootNote` (0 = C, ..., 11 = B).
inline double NearestScaleMidiNote(double exactMidi, ScaleType scale, int rootNote) noexcept {
    if (scale == ScaleType::Continuous) {
        return exactMidi;
    }
    const int safeRoot = ((rootNote % 12) + 12) % 12;
    const uint16_t mask = GetScaleBitmask(scale);
    const int base = static_cast<int>(std::floor(exactMidi));

    double bestNote = exactMidi;
    double bestDist = 1e9;
    // Searching [-12, +12] guarantees covering at least one scale degree in each direction.
    for (int offset = -12; offset <= 12; ++offset) {
        const int candidate = base + offset;
        const int degree = (((candidate - safeRoot) % 12) + 12) % 12;
        if ((mask & (1u << degree)) != 0u) {
            const double dist = std::abs(static_cast<double>(candidate) - exactMidi);
            if (dist < bestDist) {
                bestDist = dist;
                bestNote = static_cast<double>(candidate);
            }
        }
    }
    return bestNote;
}

/// Applies musical scale pitch-assist to an input frequency.
/// `assistStrength` in [0, 1]: 0 = completely free continuous theremin, 1 = snapped to scale degree
/// while still transitioning smoothly between adjacent notes.
inline double ApplyPitchAssist(double rawFreqHz, ScaleType scale, int rootNote, double assistStrength) noexcept {
    const double safeFreq = (std::isfinite(rawFreqHz) && rawFreqHz > 1.0) ? rawFreqHz : 440.0;
    const double strength = Clamp(assistStrength, 0.0, 1.0);
    if (scale == ScaleType::Continuous || strength <= 0.0001) {
        return safeFreq;
    }
    const double exactMidi = FrequencyToMidi(safeFreq);
    const double snappedMidi = NearestScaleMidiNote(exactMidi, scale, rootNote);
    const double blendedMidi = exactMidi + (snappedMidi - exactMidi) * strength;
    return MidiToFrequency(blendedMidi);
}

inline NoteInfo DescribeFrequency(double freqHz) {
    static constexpr std::array<const char*, 12> kNoteNames = {
        "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"
    };
    NoteInfo info;
    info.exactMidi = FrequencyToMidi(freqHz);
    info.midiNote = static_cast<int>(std::lround(info.exactMidi));
    info.cents = (info.exactMidi - static_cast<double>(info.midiNote)) * 100.0;

    const int pitchClass = ((info.midiNote % 12) + 12) % 12;
    const int octave = (info.midiNote / 12) - 1;
    info.name = std::string(kNoteNames[static_cast<size_t>(pitchClass)]) + std::to_string(octave);
    return info;
}

/// One-Euro Filter (Casiez, Roussel & Vogel, CHI 2012) for low-latency, jitter-free hand tracking.
/// Heavily smooths jitter when the hand is steady while preserving instant response for fast glides & vibrato.
class OneEuroFilter {
public:
    OneEuroFilter(double minCutoffHz = 1.6, double beta = 0.04, double derivCutoffHz = 1.0) noexcept
        : m_minCutoff(minCutoffHz), m_beta(beta), m_derivCutoff(derivCutoffHz) {}

    void Reset() noexcept {
        m_initialized = false;
        m_prevFiltered = 0.0;
        m_prevDeriv = 0.0;
    }

    void SetParameters(double minCutoffHz, double beta, double derivCutoffHz = 1.0) noexcept {
        m_minCutoff = (std::isfinite(minCutoffHz) && minCutoffHz > 0.05) ? minCutoffHz : 0.05;
        m_beta = (std::isfinite(beta) && beta >= 0.0) ? beta : 0.0;
        m_derivCutoff = (std::isfinite(derivCutoffHz) && derivCutoffHz > 0.05) ? derivCutoffHz : 0.05;
    }

    double Filter(double value, double dtSeconds) noexcept {
        if (!std::isfinite(value)) {
            return m_initialized ? m_prevFiltered : 0.0;
        }
        const double safeDt = std::isfinite(dtSeconds) ? dtSeconds : 0.0;
        if (!m_initialized || safeDt <= 1e-6) {
            m_initialized = true;
            m_prevFiltered = value;
            m_prevDeriv = 0.0;
            return value;
        }

        const double clampedDt = Clamp(safeDt, 0.001, 0.25);
        const double rawDeriv = (value - m_prevFiltered) / clampedDt;
        const double alphaD = Alpha(clampedDt, m_derivCutoff);
        const double filteredDeriv = alphaD * rawDeriv + (1.0 - alphaD) * m_prevDeriv;

        const double dynamicCutoff = m_minCutoff + m_beta * std::abs(filteredDeriv);
        const double alpha = Alpha(clampedDt, dynamicCutoff);
        const double filtered = alpha * value + (1.0 - alpha) * m_prevFiltered;

        m_prevFiltered = filtered;
        m_prevDeriv = filteredDeriv;
        return filtered;
    }

private:
    static double Alpha(double dt, double cutoffHz) noexcept {
        const double tau = 1.0 / (kTwoPi * cutoffHz);
        return 1.0 / (1.0 + tau / dt);
    }

    double m_minCutoff = 1.6;
    double m_beta = 0.04;
    double m_derivCutoff = 1.0;
    bool m_initialized = false;
    double m_prevFiltered = 0.0;
    double m_prevDeriv = 0.0;
};

} // namespace theremin::core
