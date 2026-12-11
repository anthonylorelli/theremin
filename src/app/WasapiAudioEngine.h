#pragma once

#include "../core/ThereminSynth.h"

#include <atomic>
#include <memory>
#include <string>
#include <thread>

namespace theremin::app {

/// Low-latency event-driven Windows WASAPI audio output engine.
/// Renders stereo audio directly from `ThereminSynth` on a real-time MMCSS "Pro Audio" thread.
class WasapiAudioEngine {
public:
    explicit WasapiAudioEngine(std::shared_ptr<theremin::core::ThereminSynth> synth);
    ~WasapiAudioEngine();

    WasapiAudioEngine(const WasapiAudioEngine&) = delete;
    WasapiAudioEngine& operator=(const WasapiAudioEngine&) = delete;

    /// Starts the WASAPI output stream. Returns true on success; populates `outError` on failure.
    bool Start(std::wstring& outError);

    /// Stops playback and joins the audio render thread cleanly.
    void Stop();

    bool IsRunning() const noexcept { return m_running.load(std::memory_order_acquire); }
    uint32_t GetSampleRate() const noexcept { return m_sampleRate.load(std::memory_order_relaxed); }

private:
    void RenderThreadProc();

    std::shared_ptr<theremin::core::ThereminSynth> m_synth;
    std::atomic<bool> m_running{false};
    std::atomic<bool> m_stopRequested{false};
    std::atomic<uint32_t> m_sampleRate{48000};
    void* m_stopEvent = nullptr; // HANDLE
    std::thread m_thread;
    std::wstring m_initError;
    bool m_initSucceeded = false;
    void* m_initDoneEvent = nullptr; // HANDLE
};

} // namespace theremin::app
