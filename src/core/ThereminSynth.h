#pragma once

#include "ThereminMath.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace theremin::core {

struct SynthTelemetry {
    double currentFrequencyHz = 440.0;
    double currentGain = 0.0;
    float peakLevel = 0.0f;
};

/// Real-time lock-free stereo theremin synthesizer.
/// All Set* methods are safe to call from the UI or vision thread; RenderStereo() is allocation-free
/// and noexcept so it can run directly inside a WASAPI real-time audio callback.
class ThereminSynth {
public:
    static constexpr size_t kOscilloscopeSamples = 256;

    explicit ThereminSynth(uint32_t sampleRate = 48000);

    void SetSampleRate(uint32_t sampleRate) noexcept;
    uint32_t GetSampleRate() const noexcept { return m_sampleRate.load(std::memory_order_relaxed); }

    /// Updates continuous hand controls: normalizedPitch in [0, 1], normalizedVolume in [0, 1].
    void SetHandControl(double normalizedPitch, double normalizedVolume) noexcept;

    /// Direct frequency/gain override (e.g. for calibration or unit testing).
    void SetTargetFrequencyAndGain(double freqHz, double gain) noexcept;

    void SetFrequencyRange(double minFreqHz, double maxFreqHz) noexcept;
    void SetWaveform(WaveformType waveform) noexcept;
    void SetScale(ScaleType scale) noexcept;
    void SetRootNote(int rootNote) noexcept;
    void SetPitchAssist(double strength) noexcept;
    void SetVibrato(double depthCents, double rateHz) noexcept;
    void SetReverbMix(double mix) noexcept;
    void SetMasterVolume(double volume) noexcept;
    void SetMuted(bool muted) noexcept;

    bool IsMuted() const noexcept { return m_muted.load(std::memory_order_relaxed); }

    /// Renders `frameCount` interleaved stereo float frames (2 * frameCount samples).
    void RenderStereo(float* interleavedOut, size_t frameCount) noexcept;

    /// Copies the latest rendered waveform snapshot for UI oscilloscope visualization.
    void CopyOscilloscope(std::array<float, kOscilloscopeSamples>& outSamples) const noexcept;

    /// Returns the most recently rendered pitch, gain, and peak meter level.
    SynthTelemetry GetTelemetry() const noexcept;

private:
    struct CombFilter {
        static constexpr size_t kMaxDelay = 8192;
        std::array<float, kMaxDelay> buffer{};
        size_t delaySamples = 1557;
        size_t index = 0;
        float feedback = 0.78f;
        float damp = 0.25f;
        float filterStore = 0.0f;

        void Configure(size_t delay, float fb, float damping) noexcept;
        void Clear() noexcept;
        float Process(float input) noexcept;
    };

    struct AllpassFilter {
        static constexpr size_t kMaxDelay = 4096;
        std::array<float, kMaxDelay> buffer{};
        size_t delaySamples = 556;
        size_t index = 0;
        float feedback = 0.5f;

        void Configure(size_t delay, float fb) noexcept;
        void Clear() noexcept;
        float Process(float input) noexcept;
    };

    void ConfigureReverbForSampleRate(uint32_t sampleRate) noexcept;
    float GenerateOscillatorSample(
        WaveformType waveform,
        double phase,
        double detunedPhase,
        double subPhase,
        double phaseInc,
        double gain) noexcept;
    static double PolyBlep(double t, double dt) noexcept;

    // Control targets (written by UI/vision thread, read by audio thread)
    std::atomic<uint32_t> m_sampleRate{48000};
    std::atomic<double> m_minFreqHz{130.81278}; // C3
    std::atomic<double> m_maxFreqHz{1046.50226}; // C6
    std::atomic<double> m_targetFreqHz{440.0};
    std::atomic<double> m_targetGain{0.0};
    std::atomic<int32_t> m_waveform{static_cast<int32_t>(WaveformType::ClassicTheremin)};
    std::atomic<int32_t> m_scale{static_cast<int32_t>(ScaleType::Continuous)};
    std::atomic<int32_t> m_rootNote{0}; // C
    std::atomic<double> m_pitchAssist{0.0};
    std::atomic<double> m_vibratoDepthCents{12.0};
    std::atomic<double> m_vibratoRateHz{5.5};
    std::atomic<double> m_reverbMix{0.22};
    std::atomic<double> m_masterVolume{0.80};
    std::atomic<bool> m_muted{false};

    // Audio-thread DSP state
    uint32_t m_configuredSampleRate = 0;
    double m_phase = 0.0;
    double m_detunedPhase = 0.0;
    double m_subPhase = 0.0;
    double m_lfoPhase = 0.0;
    double m_smoothedFreqHz = 440.0;
    double m_smoothedGain = 0.0;
    float m_lpFilterState = 0.0f;

    // Stereo Schroeder/Freeverb-lite reverb banks
    std::array<CombFilter, 4> m_combL{};
    std::array<CombFilter, 4> m_combR{};
    std::array<AllpassFilter, 2> m_allpassL{};
    std::array<AllpassFilter, 2> m_allpassR{};

    // Lock-free telemetry & oscilloscope snapshot
    std::array<std::atomic<float>, kOscilloscopeSamples> m_scopeRing{};
    std::atomic<uint32_t> m_scopeWritePos{0};
    std::atomic<double> m_telemetryFreqHz{440.0};
    std::atomic<double> m_telemetryGain{0.0};
    std::atomic<float> m_telemetryPeak{0.0f};
};

} // namespace theremin::core
