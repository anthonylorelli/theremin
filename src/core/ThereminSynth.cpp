#include "ThereminSynth.h"

#include <algorithm>
#include <cmath>

namespace theremin::core {

void ThereminSynth::CombFilter::Configure(size_t delay, float fb, float damping) noexcept {
    delaySamples = (delay < 1) ? 1 : ((delay >= kMaxDelay) ? (kMaxDelay - 1) : delay);
    feedback = fb;
    damp = damping;
    Clear();
}

void ThereminSynth::CombFilter::Clear() noexcept {
    buffer.fill(0.0f);
    index = 0;
    filterStore = 0.0f;
}

float ThereminSynth::CombFilter::Process(float input) noexcept {
    const float output = buffer[index];
    filterStore = output * (1.0f - damp) + filterStore * damp;
    buffer[index] = input + filterStore * feedback;
    index = (index + 1) % delaySamples;
    return output;
}

void ThereminSynth::AllpassFilter::Configure(size_t delay, float fb) noexcept {
    delaySamples = (delay < 1) ? 1 : ((delay >= kMaxDelay) ? (kMaxDelay - 1) : delay);
    feedback = fb;
    Clear();
}

void ThereminSynth::AllpassFilter::Clear() noexcept {
    buffer.fill(0.0f);
    index = 0;
}

float ThereminSynth::AllpassFilter::Process(float input) noexcept {
    const float buffered = buffer[index];
    const float output = -input + buffered;
    buffer[index] = input + buffered * feedback;
    index = (index + 1) % delaySamples;
    return output;
}

ThereminSynth::ThereminSynth(uint32_t sampleRate) {
    for (auto& sample : m_scopeRing) {
        sample.store(0.0f, std::memory_order_relaxed);
    }
    const uint32_t clamped = (sampleRate < 8000u) ? 8000u : ((sampleRate > 192000u) ? 192000u : sampleRate);
    m_sampleRate.store(clamped, std::memory_order_relaxed);
    ConfigureReverbForSampleRate(clamped);
    m_configuredSampleRate = clamped;
}

void ThereminSynth::SetSampleRate(uint32_t sampleRate) noexcept {
    const uint32_t clamped = (sampleRate < 8000u) ? 8000u : ((sampleRate > 192000u) ? 192000u : sampleRate);
    m_sampleRate.store(clamped, std::memory_order_relaxed);
}

void ThereminSynth::ConfigureReverbForSampleRate(uint32_t sampleRate) noexcept {
    const double scale = static_cast<double>(sampleRate) / 44100.0;
    constexpr std::array<size_t, 4> kBaseComb = {1116, 1188, 1277, 1356};
    constexpr std::array<size_t, 2> kBaseAllpass = {556, 441};
    constexpr size_t kStereoSpread = 23;

    for (size_t i = 0; i < 4; ++i) {
        const size_t dL = static_cast<size_t>(static_cast<double>(kBaseComb[i]) * scale);
        const size_t dR = static_cast<size_t>(static_cast<double>(kBaseComb[i] + kStereoSpread) * scale);
        m_combL[i].Configure(dL, 0.80f, 0.28f);
        m_combR[i].Configure(dR, 0.80f, 0.28f);
    }
    for (size_t i = 0; i < 2; ++i) {
        const size_t dL = static_cast<size_t>(static_cast<double>(kBaseAllpass[i]) * scale);
        const size_t dR = static_cast<size_t>(static_cast<double>(kBaseAllpass[i] + kStereoSpread) * scale);
        m_allpassL[i].Configure(dL, 0.5f);
        m_allpassR[i].Configure(dR, 0.5f);
    }
}

void ThereminSynth::SetHandControl(double normalizedPitch, double normalizedVolume) noexcept {
    const double minF = m_minFreqHz.load(std::memory_order_relaxed);
    const double maxF = m_maxFreqHz.load(std::memory_order_relaxed);
    const double rawFreq = NormalizedPitchToFrequency(normalizedPitch, minF, maxF);
    const double gain = NormalizedVolumeToGain(normalizedVolume);
    m_targetFreqHz.store(rawFreq, std::memory_order_relaxed);
    m_targetGain.store(gain, std::memory_order_relaxed);
}

void ThereminSynth::SetTargetFrequencyAndGain(double freqHz, double gain) noexcept {
    m_targetFreqHz.store(Clamp(freqHz, 20.0, 12000.0), std::memory_order_relaxed);
    m_targetGain.store(Clamp(gain, 0.0, 1.0), std::memory_order_relaxed);
}

void ThereminSynth::SetFrequencyRange(double minFreqHz, double maxFreqHz) noexcept {
    const double safeMin = Clamp(minFreqHz, 30.0, 4000.0);
    const double safeMax = Clamp(maxFreqHz, safeMin + 20.0, 8000.0);
    m_minFreqHz.store(safeMin, std::memory_order_relaxed);
    m_maxFreqHz.store(safeMax, std::memory_order_relaxed);
}

void ThereminSynth::SetWaveform(WaveformType waveform) noexcept {
    m_waveform.store(static_cast<int32_t>(waveform), std::memory_order_relaxed);
}

void ThereminSynth::SetScale(ScaleType scale) noexcept {
    m_scale.store(static_cast<int32_t>(scale), std::memory_order_relaxed);
}

void ThereminSynth::SetRootNote(int rootNote) noexcept {
    m_rootNote.store(((rootNote % 12) + 12) % 12, std::memory_order_relaxed);
}

void ThereminSynth::SetPitchAssist(double strength) noexcept {
    m_pitchAssist.store(Clamp(strength, 0.0, 1.0), std::memory_order_relaxed);
}

void ThereminSynth::SetVibrato(double depthCents, double rateHz) noexcept {
    m_vibratoDepthCents.store(Clamp(depthCents, 0.0, 100.0), std::memory_order_relaxed);
    m_vibratoRateHz.store(Clamp(rateHz, 0.5, 14.0), std::memory_order_relaxed);
}

void ThereminSynth::SetReverbMix(double mix) noexcept {
    m_reverbMix.store(Clamp(mix, 0.0, 0.85), std::memory_order_relaxed);
}

void ThereminSynth::SetMasterVolume(double volume) noexcept {
    m_masterVolume.store(Clamp(volume, 0.0, 1.0), std::memory_order_relaxed);
}

void ThereminSynth::SetMuted(bool muted) noexcept {
    m_muted.store(muted, std::memory_order_relaxed);
}

double ThereminSynth::PolyBlep(double t, double dt) noexcept {
    if (dt <= 0.0) {
        return 0.0;
    }
    if (t < dt) {
        t /= dt;
        return t + t - t * t - 1.0;
    }
    if (t > 1.0 - dt) {
        t = (t - 1.0) / dt;
        return t * t + t + t + 1.0;
    }
    return 0.0;
}

float ThereminSynth::GenerateOscillatorSample(
    WaveformType waveform,
    double phase,
    double detunedPhase,
    double subPhase,
    double phaseInc,
    double gain) noexcept {
    const double angle = phase * kTwoPi;

    switch (waveform) {
        case WaveformType::PureSine: {
            return static_cast<float>(std::sin(angle));
        }

        case WaveformType::ClassicTheremin: {
            // RCA / Moog Etherwave-inspired voice: warm fundamental with gentle volume-dependent
            // 2nd and 3rd harmonics plus subtle soft saturation.
            const double h1 = std::sin(angle);
            const double h2 = std::sin(2.0 * angle) * (0.14 + 0.14 * gain);
            const double h3 = std::sin(3.0 * angle) * (0.04 + 0.07 * gain);
            const double h4 = std::sin(4.0 * angle) * (0.015 * gain);
            const double raw = (h1 + h2 + h3 + h4) * 0.85;
            return static_cast<float>(std::tanh(raw * 1.15));
        }

        case WaveformType::WarmTriangle: {
            const double tri = 1.0 - 4.0 * std::abs(phase - 0.5);
            // Blend slight fundamental sine for silkiness
            return static_cast<float>(0.78 * tri + 0.22 * std::sin(angle));
        }

        case WaveformType::CelloSaw: {
            // Band-limited PolyBLEP sawtooth through a warm one-pole low-pass filter
            double saw = 2.0 * phase - 1.0;
            saw -= PolyBlep(phase, phaseInc);
            const float lpCoeff = static_cast<float>(Clamp(0.14 + 0.22 * gain, 0.08, 0.45));
            m_lpFilterState += lpCoeff * (static_cast<float>(saw) - m_lpFilterState);
            return m_lpFilterState * 1.25f;
        }

        case WaveformType::EtherealPad: {
            const double dAngle = detunedPhase * kTwoPi;
            const double subAngle = subPhase * kTwoPi;
            const double v1 = std::sin(angle) + 0.22 * std::sin(2.0 * angle);
            const double v2 = std::sin(dAngle) + 0.18 * std::sin(3.0 * dAngle);
            const double sub = 0.28 * std::sin(subAngle);
            return static_cast<float>((v1 + v2 + sub) * 0.42);
        }

        default:
            return static_cast<float>(std::sin(angle));
    }
}

void ThereminSynth::RenderStereo(float* interleavedOut, size_t frameCount) noexcept {
    if (interleavedOut == nullptr || frameCount == 0) {
        return;
    }

    const uint32_t currentSr = m_sampleRate.load(std::memory_order_relaxed);
    if (currentSr != m_configuredSampleRate) {
        ConfigureReverbForSampleRate(currentSr);
        m_configuredSampleRate = currentSr;
    }
    const double sr = static_cast<double>(currentSr);
    const double rawTargetFreq = m_targetFreqHz.load(std::memory_order_relaxed);
    const auto scale = static_cast<ScaleType>(m_scale.load(std::memory_order_relaxed));
    const int rootNote = m_rootNote.load(std::memory_order_relaxed);
    const double pitchAssist = m_pitchAssist.load(std::memory_order_relaxed);
    const double assistedFreq = ApplyPitchAssist(rawTargetFreq, scale, rootNote, pitchAssist);

    const bool muted = m_muted.load(std::memory_order_relaxed);
    const double masterVol = m_masterVolume.load(std::memory_order_relaxed);
    const double targetGain = muted ? 0.0 : (m_targetGain.load(std::memory_order_relaxed) * masterVol);
    const auto waveform = static_cast<WaveformType>(m_waveform.load(std::memory_order_relaxed));
    const double vibDepthCents = m_vibratoDepthCents.load(std::memory_order_relaxed);
    const double vibRateHz = m_vibratoRateHz.load(std::memory_order_relaxed);
    const float reverbMix = static_cast<float>(m_reverbMix.load(std::memory_order_relaxed));

    // Per-sample smoothing coefficients (~8 ms for pitch glissando, ~12 ms for amplitude)
    const double freqAlpha = 1.0 - std::exp(-1.0 / (0.008 * sr));
    const double gainAlpha = 1.0 - std::exp(-1.0 / (0.012 * sr));
    const double lfoInc = vibRateHz / sr;

    float blockPeak = 0.0f;
    uint32_t writePos = m_scopeWritePos.load(std::memory_order_relaxed);

    for (size_t i = 0; i < frameCount; ++i) {
        // Exponential frequency glide in log-like ratio space feels most musical
        m_smoothedFreqHz += (assistedFreq - m_smoothedFreqHz) * freqAlpha;
        m_smoothedGain += (targetGain - m_smoothedGain) * gainAlpha;

        // Subtle LFO vibrato scaled slightly by gain so silence stays quiet
        const double lfo = std::sin(m_lfoPhase * kTwoPi);
        m_lfoPhase += lfoInc;
        if (m_lfoPhase >= 1.0) {
            m_lfoPhase -= 1.0;
        }

        const double vibMultiplier = (vibDepthCents > 0.05)
            ? std::pow(2.0, (vibDepthCents * lfo) / 1200.0)
            : 1.0;
        const double instFreq = Clamp(m_smoothedFreqHz * vibMultiplier, 20.0, sr * 0.45);
        const double phaseInc = instFreq / sr;

        const float oscSample = GenerateOscillatorSample(
            waveform, m_phase, m_detunedPhase, m_subPhase, phaseInc, m_smoothedGain);

        m_phase += phaseInc;
        if (m_phase >= 1.0) {
            m_phase -= 1.0;
        }
        // Slight chorus detuning (+5 cents) for EtherealPad
        m_detunedPhase += phaseInc * 1.002892;
        if (m_detunedPhase >= 1.0) {
            m_detunedPhase -= 1.0;
        }
        // True sub-octave phase accumulator (-1 octave) for EtherealPad
        m_subPhase += phaseInc * 0.5;
        if (m_subPhase >= 1.0) {
            m_subPhase -= 1.0;
        }

        const float dry = oscSample * static_cast<float>(m_smoothedGain) * 0.65f;

        float outL = dry;
        float outR = dry;
        if (reverbMix > 0.001f) {
            const float reverbIn = dry * 0.25f;
            float wetL = 0.0f;
            float wetR = 0.0f;
            for (size_t c = 0; c < 4; ++c) {
                wetL += m_combL[c].Process(reverbIn);
                wetR += m_combR[c].Process(reverbIn);
            }
            for (size_t a = 0; a < 2; ++a) {
                wetL = m_allpassL[a].Process(wetL);
                wetR = m_allpassR[a].Process(wetR);
            }
            const float dryMix = 1.0f - reverbMix * 0.45f;
            outL = dry * dryMix + wetL * reverbMix;
            outR = dry * dryMix + wetR * reverbMix;
        }

        // Gentle soft limiter prevents digital harshness
        outL = std::tanh(outL);
        outR = std::tanh(outR);

        interleavedOut[2 * i] = outL;
        interleavedOut[2 * i + 1] = outR;

        const float mono = 0.5f * (outL + outR);
        const float absMono = std::abs(mono);
        if (absMono > blockPeak) {
            blockPeak = absMono;
        }

        // Decimate oscilloscope writes slightly (every 2 samples) for a crisp ~10 ms window
        if ((i & 1u) == 0u) {
            m_scopeRing[writePos].store(mono, std::memory_order_relaxed);
            writePos = (writePos + 1u) % static_cast<uint32_t>(kOscilloscopeSamples);
        }
    }

    m_scopeWritePos.store(writePos, std::memory_order_release);
    m_telemetryFreqHz.store(m_smoothedFreqHz, std::memory_order_relaxed);
    m_telemetryGain.store(m_smoothedGain, std::memory_order_relaxed);
    m_telemetryPeak.store(blockPeak, std::memory_order_relaxed);
}

void ThereminSynth::CopyOscilloscope(std::array<float, kOscilloscopeSamples>& outSamples) const noexcept {
    const uint32_t head = m_scopeWritePos.load(std::memory_order_acquire);
    for (size_t i = 0; i < kOscilloscopeSamples; ++i) {
        const size_t idx = (static_cast<size_t>(head) + i) % kOscilloscopeSamples;
        outSamples[i] = m_scopeRing[idx].load(std::memory_order_relaxed);
    }
}

SynthTelemetry ThereminSynth::GetTelemetry() const noexcept {
    SynthTelemetry t;
    t.currentFrequencyHz = m_telemetryFreqHz.load(std::memory_order_relaxed);
    t.currentGain = m_telemetryGain.load(std::memory_order_relaxed);
    t.peakLevel = m_telemetryPeak.load(std::memory_order_relaxed);
    return t;
}

} // namespace theremin::core
