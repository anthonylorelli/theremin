#include "pch.h"
#include "WasapiAudioEngine.h"

#include <audioclient.h>
#include <avrt.h>
#include <ksmedia.h>
#include <mmdeviceapi.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

#pragma comment(lib, "avrt.lib")
#pragma comment(lib, "ole32.lib")

namespace theremin::app {

namespace {

bool IsIeeeFloatFormat(const WAVEFORMATEX* fmt) noexcept {
    if (fmt == nullptr) {
        return false;
    }
    if (fmt->wFormatTag == WAVE_FORMAT_IEEE_FLOAT && fmt->wBitsPerSample == 32) {
        return true;
    }
    if (fmt->wFormatTag == WAVE_FORMAT_EXTENSIBLE && fmt->cbSize >= 22) {
        const auto* ext = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(fmt);
        return IsEqualGUID(ext->SubFormat, KSDATAFORMAT_SUBTYPE_IEEE_FLOAT) && fmt->wBitsPerSample == 32;
    }
    return false;
}

bool IsPcm16Format(const WAVEFORMATEX* fmt) noexcept {
    if (fmt == nullptr) {
        return false;
    }
    if (fmt->wFormatTag == WAVE_FORMAT_PCM && fmt->wBitsPerSample == 16) {
        return true;
    }
    if (fmt->wFormatTag == WAVE_FORMAT_EXTENSIBLE && fmt->cbSize >= 22) {
        const auto* ext = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(fmt);
        return IsEqualGUID(ext->SubFormat, KSDATAFORMAT_SUBTYPE_PCM) && fmt->wBitsPerSample == 16;
    }
    return false;
}

std::wstring FormatHResult(const wchar_t* context, HRESULT hr) {
    wchar_t buf[256]{};
    swprintf_s(buf, L"%s (HRESULT 0x%08X)", context, static_cast<unsigned int>(hr));
    return buf;
}

} // namespace

WasapiAudioEngine::WasapiAudioEngine(std::shared_ptr<theremin::core::ThereminSynth> synth)
    : m_synth(std::move(synth)) {}

WasapiAudioEngine::~WasapiAudioEngine() {
    Stop();
}

bool WasapiAudioEngine::Start(std::wstring& outError) {
    if (m_running.load(std::memory_order_acquire)) {
        return true;
    }

    Stop();

    m_stopRequested.store(false, std::memory_order_release);
    m_initSucceeded = false;
    m_initError.clear();

    m_stopEvent = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
    m_initDoneEvent = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (m_stopEvent == nullptr || m_initDoneEvent == nullptr) {
        outError = L"Failed to create audio synchronization events.";
        Stop();
        return false;
    }

    m_thread = std::thread(&WasapiAudioEngine::RenderThreadProc, this);
    ::WaitForSingleObject(m_initDoneEvent, 5000);

    if (!m_initSucceeded) {
        outError = m_initError.empty() ? L"Audio engine initialization failed." : m_initError;
        Stop();
        return false;
    }

    return true;
}

void WasapiAudioEngine::Stop() {
    m_stopRequested.store(true, std::memory_order_release);
    if (m_stopEvent != nullptr) {
        ::SetEvent(static_cast<HANDLE>(m_stopEvent));
    }
    if (m_thread.joinable()) {
        m_thread.join();
    }
    if (m_stopEvent != nullptr) {
        ::CloseHandle(static_cast<HANDLE>(m_stopEvent));
        m_stopEvent = nullptr;
    }
    if (m_initDoneEvent != nullptr) {
        ::CloseHandle(static_cast<HANDLE>(m_initDoneEvent));
        m_initDoneEvent = nullptr;
    }
    m_running.store(false, std::memory_order_release);
}

void WasapiAudioEngine::RenderThreadProc() {
    const HRESULT comHr = ::CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool uninitCom = SUCCEEDED(comHr);

    auto signalInitFailed = [&](std::wstring msg) {
        m_initError = std::move(msg);
        m_initSucceeded = false;
        if (m_initDoneEvent != nullptr) {
            ::SetEvent(static_cast<HANDLE>(m_initDoneEvent));
        }
    };

    winrt::com_ptr<IMMDeviceEnumerator> enumerator;
    HRESULT hr = ::CoCreateInstance(
        __uuidof(MMDeviceEnumerator),
        nullptr,
        CLSCTX_ALL,
        IID_PPV_ARGS(enumerator.put()));
    if (FAILED(hr)) {
        signalInitFailed(FormatHResult(L"CoCreateInstance(MMDeviceEnumerator) failed", hr));
        if (uninitCom) ::CoUninitialize();
        return;
    }

    winrt::com_ptr<IMMDevice> device;
    hr = enumerator->GetDefaultAudioEndpoint(eRender, eConsole, device.put());
    if (FAILED(hr)) {
        signalInitFailed(FormatHResult(L"No default audio output device found", hr));
        if (uninitCom) ::CoUninitialize();
        return;
    }

    winrt::com_ptr<IAudioClient> audioClient;
    hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, audioClient.put_void());
    if (FAILED(hr)) {
        signalInitFailed(FormatHResult(L"IMMDevice::Activate(IAudioClient) failed", hr));
        if (uninitCom) ::CoUninitialize();
        return;
    }

    WAVEFORMATEX* mixFormat = nullptr;
    hr = audioClient->GetMixFormat(&mixFormat);
    if (FAILED(hr) || mixFormat == nullptr) {
        signalInitFailed(FormatHResult(L"IAudioClient::GetMixFormat failed", hr));
        if (uninitCom) ::CoUninitialize();
        return;
    }

    const bool useFloat = IsIeeeFloatFormat(mixFormat);
    const bool usePcm16 = !useFloat && IsPcm16Format(mixFormat);
    if (!useFloat && !usePcm16) {
        ::CoTaskMemFree(mixFormat);
        signalInitFailed(L"Unsupported WASAPI mix format (expected 32-bit float or 16-bit PCM).");
        if (uninitCom) ::CoUninitialize();
        return;
    }

    const uint32_t sampleRate = mixFormat->nSamplesPerSec;
    const uint16_t channels = mixFormat->nChannels;
    m_sampleRate.store(sampleRate, std::memory_order_relaxed);
    if (m_synth) {
        m_synth->SetSampleRate(sampleRate);
    }

    REFERENCE_TIME defaultPeriod = 0;
    REFERENCE_TIME minPeriod = 0;
    audioClient->GetDevicePeriod(&defaultPeriod, &minPeriod);
    // Use default device period (~10 ms on Windows 10/11) for glitch-free low latency
    const REFERENCE_TIME bufferDuration = (defaultPeriod > 0) ? defaultPeriod : 100000;

    hr = audioClient->Initialize(
        AUDCLNT_SHAREMODE_SHARED,
        AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
        bufferDuration,
        0,
        mixFormat,
        nullptr);
    if (FAILED(hr)) {
        // Retry with duration = 0 to let WASAPI choose its optimal aligned shared-mode buffer
        hr = audioClient->Initialize(
            AUDCLNT_SHAREMODE_SHARED,
            AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
            0,
            0,
            mixFormat,
            nullptr);
    }
    ::CoTaskMemFree(mixFormat);
    mixFormat = nullptr;

    if (FAILED(hr)) {
        signalInitFailed(FormatHResult(L"IAudioClient::Initialize failed", hr));
        if (uninitCom) ::CoUninitialize();
        return;
    }

    HANDLE bufferReadyEvent = ::CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (bufferReadyEvent == nullptr) {
        signalInitFailed(L"Failed to create WASAPI buffer event.");
        if (uninitCom) ::CoUninitialize();
        return;
    }

    hr = audioClient->SetEventHandle(bufferReadyEvent);
    if (FAILED(hr)) {
        ::CloseHandle(bufferReadyEvent);
        signalInitFailed(FormatHResult(L"IAudioClient::SetEventHandle failed", hr));
        if (uninitCom) ::CoUninitialize();
        return;
    }

    UINT32 bufferFrameCount = 0;
    hr = audioClient->GetBufferSize(&bufferFrameCount);
    if (FAILED(hr) || bufferFrameCount == 0) {
        ::CloseHandle(bufferReadyEvent);
        signalInitFailed(FormatHResult(L"IAudioClient::GetBufferSize failed", hr));
        if (uninitCom) ::CoUninitialize();
        return;
    }

    winrt::com_ptr<IAudioRenderClient> renderClient;
    hr = audioClient->GetService(IID_PPV_ARGS(renderClient.put()));
    if (FAILED(hr)) {
        ::CloseHandle(bufferReadyEvent);
        signalInitFailed(FormatHResult(L"IAudioClient::GetService(IAudioRenderClient) failed", hr));
        if (uninitCom) ::CoUninitialize();
        return;
    }

    // Pre-allocate stereo scratch buffer once (zero allocations inside the render loop)
    std::vector<float> stereoScratch(static_cast<size_t>(bufferFrameCount) * 2, 0.0f);

    // Prime initial buffer with silence
    BYTE* primeData = nullptr;
    if (SUCCEEDED(renderClient->GetBuffer(bufferFrameCount, &primeData))) {
        renderClient->ReleaseBuffer(bufferFrameCount, AUDCLNT_BUFFERFLAGS_SILENT);
    }

    hr = audioClient->Start();
    if (FAILED(hr)) {
        ::CloseHandle(bufferReadyEvent);
        signalInitFailed(FormatHResult(L"IAudioClient::Start failed", hr));
        if (uninitCom) ::CoUninitialize();
        return;
    }

    // Boost thread scheduling class for real-time audio
    DWORD mmcssTaskIndex = 0;
    HANDLE mmcssHandle = ::AvSetMmThreadCharacteristicsW(L"Pro Audio", &mmcssTaskIndex);

    m_running.store(true, std::memory_order_release);
    m_initSucceeded = true;
    if (m_initDoneEvent != nullptr) {
        ::SetEvent(static_cast<HANDLE>(m_initDoneEvent));
    }

    HANDLE waitHandles[2] = { static_cast<HANDLE>(m_stopEvent), bufferReadyEvent };

    while (!m_stopRequested.load(std::memory_order_acquire)) {
        const DWORD waitRes = ::WaitForMultipleObjects(2, waitHandles, FALSE, 250);
        if (waitRes == WAIT_OBJECT_0) {
            break; // Stop requested
        }
        if (waitRes != WAIT_OBJECT_0 + 1) {
            continue;
        }

        UINT32 paddingFrames = 0;
        if (FAILED(audioClient->GetCurrentPadding(&paddingFrames))) {
            break;
        }
        if (paddingFrames >= bufferFrameCount) {
            continue;
        }

        const UINT32 framesToWrite = bufferFrameCount - paddingFrames;
        BYTE* dstBuffer = nullptr;
        if (FAILED(renderClient->GetBuffer(framesToWrite, &dstBuffer)) || dstBuffer == nullptr) {
            break;
        }

        if (m_synth) {
            m_synth->RenderStereo(stereoScratch.data(), framesToWrite);
        } else {
            std::fill(stereoScratch.begin(), stereoScratch.begin() + static_cast<size_t>(framesToWrite) * 2, 0.0f);
        }

        if (useFloat) {
            auto* out = reinterpret_cast<float*>(dstBuffer);
            if (channels == 2) {
                std::memcpy(out, stereoScratch.data(), static_cast<size_t>(framesToWrite) * 2 * sizeof(float));
            } else if (channels == 1) {
                for (UINT32 f = 0; f < framesToWrite; ++f) {
                    out[f] = 0.5f * (stereoScratch[2 * f] + stereoScratch[2 * f + 1]);
                }
            } else {
                // Multi-channel output (e.g. 5.1/7.1): route stereo to Front-L / Front-R, silence others
                std::memset(out, 0, static_cast<size_t>(framesToWrite) * channels * sizeof(float));
                for (UINT32 f = 0; f < framesToWrite; ++f) {
                    out[f * channels + 0] = stereoScratch[2 * f];
                    out[f * channels + 1] = stereoScratch[2 * f + 1];
                }
            }
        } else if (usePcm16) {
            auto* out = reinterpret_cast<int16_t*>(dstBuffer);
            auto toInt16 = [](float s) -> int16_t {
                const float clamped = (s < -1.0f) ? -1.0f : ((s > 1.0f) ? 1.0f : s);
                return static_cast<int16_t>(std::lrintf(clamped * 32767.0f));
            };
            if (channels == 2) {
                for (UINT32 f = 0; f < framesToWrite; ++f) {
                    out[2 * f] = toInt16(stereoScratch[2 * f]);
                    out[2 * f + 1] = toInt16(stereoScratch[2 * f + 1]);
                }
            } else if (channels == 1) {
                for (UINT32 f = 0; f < framesToWrite; ++f) {
                    out[f] = toInt16(0.5f * (stereoScratch[2 * f] + stereoScratch[2 * f + 1]));
                }
            } else {
                std::memset(out, 0, static_cast<size_t>(framesToWrite) * channels * sizeof(int16_t));
                for (UINT32 f = 0; f < framesToWrite; ++f) {
                    out[f * channels + 0] = toInt16(stereoScratch[2 * f]);
                    out[f * channels + 1] = toInt16(stereoScratch[2 * f + 1]);
                }
            }
        }

        renderClient->ReleaseBuffer(framesToWrite, 0);
    }

    audioClient->Stop();
    if (mmcssHandle != nullptr) {
        ::AvRevertMmThreadCharacteristics(mmcssHandle);
    }
    ::CloseHandle(bufferReadyEvent);
    m_running.store(false, std::memory_order_release);

    if (uninitCom) {
        ::CoUninitialize();
    }
}

} // namespace theremin::app
