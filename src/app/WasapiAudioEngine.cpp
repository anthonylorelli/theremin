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

/// Receives Windows default playback endpoint change notifications so switching output devices
/// (e.g. Speakers -> USB Headphones) seamlessly reroutes audio without restarting the app.
class DefaultDeviceNotificationClient final : public IMMNotificationClient {
public:
    explicit DefaultDeviceNotificationClient(HANDLE deviceChangedEvent) noexcept
        : m_deviceChangedEvent(deviceChangedEvent) {}

    void DetachEvent() noexcept {
        std::lock_guard<std::mutex> lock(m_eventMutex);
        m_deviceChangedEvent = nullptr;
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) noexcept override {
        if (ppvObject == nullptr) {
            return E_POINTER;
        }
        if (IsEqualGUID(riid, __uuidof(IUnknown)) || IsEqualGUID(riid, __uuidof(IMMNotificationClient))) {
            *ppvObject = static_cast<IMMNotificationClient*>(this);
            AddRef();
            return S_OK;
        }
        *ppvObject = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() noexcept override {
        return static_cast<ULONG>(m_refCount.fetch_add(1, std::memory_order_relaxed) + 1);
    }

    ULONG STDMETHODCALLTYPE Release() noexcept override {
        const ULONG count = static_cast<ULONG>(m_refCount.fetch_sub(1, std::memory_order_acq_rel) - 1);
        if (count == 0) {
            delete this;
        }
        return count;
    }

    HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR /*pwstrDeviceId*/, DWORD /*dwNewState*/) noexcept override {
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR /*pwstrDeviceId*/) noexcept override {
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR /*pwstrDeviceId*/) noexcept override {
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(
        EDataFlow flow,
        ERole role,
        LPCWSTR /*pwstrDefaultDeviceId*/) noexcept override {
        if (flow == eRender && role == eConsole) {
            std::lock_guard<std::mutex> lock(m_eventMutex);
            if (m_deviceChangedEvent != nullptr) {
                ::SetEvent(m_deviceChangedEvent);
            }
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR /*pwstrDeviceId*/, const PROPERTYKEY /*key*/) noexcept override {
        return S_OK;
    }

private:
    ~DefaultDeviceNotificationClient() = default;

    std::atomic<ULONG> m_refCount{ 1 };
    std::mutex m_eventMutex;
    HANDLE m_deviceChangedEvent = nullptr;
};

} // namespace

WasapiAudioEngine::WasapiAudioEngine(std::shared_ptr<theremin::core::ThereminSynth> synth)
    : m_synth(std::move(synth)) {}

WasapiAudioEngine::~WasapiAudioEngine() {
    Stop();
}

std::wstring WasapiAudioEngine::GetLastError() const {
    std::lock_guard<std::mutex> lock(m_errorMutex);
    return m_lastError;
}

void WasapiAudioEngine::SetLastError(std::wstring err) {
    std::lock_guard<std::mutex> lock(m_errorMutex);
    m_lastError = std::move(err);
}

bool WasapiAudioEngine::Start(std::wstring& outError) {
    if (m_running.load(std::memory_order_acquire)) {
        return true;
    }

    Stop();

    m_stopRequested.store(false, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(m_errorMutex);
        m_initSucceeded = false;
        m_initError.clear();
        m_lastError.clear();
    }

    m_stopEvent = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
    m_initDoneEvent = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (m_stopEvent == nullptr || m_initDoneEvent == nullptr) {
        outError = L"Failed to create audio synchronization events.";
        SetLastError(outError);
        Stop();
        return false;
    }

    m_thread = std::thread(&WasapiAudioEngine::RenderThreadProc, this);
    const DWORD waitRes = ::WaitForSingleObject(m_initDoneEvent, 5000);

    if (waitRes != WAIT_OBJECT_0) {
        Stop();
        outError = L"Audio engine initialization timed out.";
        SetLastError(outError);
        return false;
    }

    bool initOk = false;
    std::wstring initErr;
    {
        std::lock_guard<std::mutex> lock(m_errorMutex);
        initOk = m_initSucceeded;
        initErr = m_initError;
    }

    if (!initOk) {
        // Keep the background render thread alive so plugging in a playback device later
        // automatically restores audio without requiring an app restart.
        // m_lastError was already set atomically inside signalInit before m_initDoneEvent fired.
        outError = initErr.empty() ? L"Audio engine initialization failed." : initErr;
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

WasapiAudioEngine::SessionOutcome WasapiAudioEngine::RunAudioSession(
    bool notifyInit,
    void* enumeratorPtr,
    void* deviceChangedEvent,
    std::wstring& outError) {
    auto signalInit = [&](bool ok, std::wstring msg) {
        if (!notifyInit) {
            return;
        }
        {
            std::lock_guard<std::mutex> lock(m_errorMutex);
            m_initSucceeded = ok;
            m_initError = std::move(msg);
            if (!ok) {
                m_lastError = m_initError.empty() ? L"Audio engine initialization failed." : m_initError;
            }
        }
        if (m_initDoneEvent != nullptr) {
            ::SetEvent(static_cast<HANDLE>(m_initDoneEvent));
        }
    };

    if (m_stopRequested.load(std::memory_order_acquire)) {
        signalInit(false, L"Audio engine start canceled.");
        return SessionOutcome::Stopped;
    }

    if (deviceChangedEvent != nullptr) {
        ::ResetEvent(static_cast<HANDLE>(deviceChangedEvent));
    }

    winrt::com_ptr<IMMDeviceEnumerator> localEnumerator;
    IMMDeviceEnumerator* enumerator = static_cast<IMMDeviceEnumerator*>(enumeratorPtr);
    HRESULT hr = S_OK;
    if (enumerator == nullptr) {
        hr = ::CoCreateInstance(
            __uuidof(MMDeviceEnumerator),
            nullptr,
            CLSCTX_ALL,
            IID_PPV_ARGS(localEnumerator.put()));
        if (FAILED(hr)) {
            outError = FormatHResult(L"CoCreateInstance(MMDeviceEnumerator) failed", hr);
            signalInit(false, outError);
            return SessionOutcome::Failed;
        }
        enumerator = localEnumerator.get();
    }

    winrt::com_ptr<IMMDevice> device;
    hr = enumerator->GetDefaultAudioEndpoint(eRender, eConsole, device.put());
    if (FAILED(hr)) {
        outError = FormatHResult(L"No default audio output device found", hr);
        signalInit(false, outError);
        return SessionOutcome::Failed;
    }

    winrt::com_ptr<IAudioClient> audioClient;
    hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, audioClient.put_void());
    if (FAILED(hr)) {
        outError = FormatHResult(L"IMMDevice::Activate(IAudioClient) failed", hr);
        signalInit(false, outError);
        return SessionOutcome::Failed;
    }

    WAVEFORMATEX* mixFormat = nullptr;
    hr = audioClient->GetMixFormat(&mixFormat);
    if (FAILED(hr) || mixFormat == nullptr) {
        outError = FormatHResult(L"IAudioClient::GetMixFormat failed", hr);
        signalInit(false, outError);
        return SessionOutcome::Failed;
    }

    const bool useFloat = IsIeeeFloatFormat(mixFormat);
    const bool usePcm16 = !useFloat && IsPcm16Format(mixFormat);
    if ((!useFloat && !usePcm16) || mixFormat->nChannels < 1 || mixFormat->nSamplesPerSec == 0) {
        ::CoTaskMemFree(mixFormat);
        outError = L"Unsupported WASAPI mix format (expected >= 1 channel, 32-bit float or 16-bit PCM).";
        signalInit(false, outError);
        return SessionOutcome::Failed;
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
        // Per WASAPI specification, re-activate a fresh IAudioClient before retrying Initialize
        audioClient = nullptr;
        hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, audioClient.put_void());
        if (SUCCEEDED(hr)) {
            hr = audioClient->Initialize(
                AUDCLNT_SHAREMODE_SHARED,
                AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
                0,
                0,
                mixFormat,
                nullptr);
        }
    }
    ::CoTaskMemFree(mixFormat);
    mixFormat = nullptr;

    if (FAILED(hr)) {
        outError = FormatHResult(L"IAudioClient::Initialize failed", hr);
        signalInit(false, outError);
        return SessionOutcome::Failed;
    }

    HANDLE bufferReadyEvent = ::CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (bufferReadyEvent == nullptr) {
        outError = L"Failed to create WASAPI buffer event.";
        signalInit(false, outError);
        return SessionOutcome::Failed;
    }

    hr = audioClient->SetEventHandle(bufferReadyEvent);
    if (FAILED(hr)) {
        ::CloseHandle(bufferReadyEvent);
        outError = FormatHResult(L"IAudioClient::SetEventHandle failed", hr);
        signalInit(false, outError);
        return SessionOutcome::Failed;
    }

    UINT32 bufferFrameCount = 0;
    hr = audioClient->GetBufferSize(&bufferFrameCount);
    if (FAILED(hr) || bufferFrameCount == 0) {
        ::CloseHandle(bufferReadyEvent);
        outError = FormatHResult(L"IAudioClient::GetBufferSize failed", hr);
        signalInit(false, outError);
        return SessionOutcome::Failed;
    }

    winrt::com_ptr<IAudioRenderClient> renderClient;
    hr = audioClient->GetService(IID_PPV_ARGS(renderClient.put()));
    if (FAILED(hr)) {
        ::CloseHandle(bufferReadyEvent);
        outError = FormatHResult(L"IAudioClient::GetService(IAudioRenderClient) failed", hr);
        signalInit(false, outError);
        return SessionOutcome::Failed;
    }

    // Pre-allocate stereo scratch buffer once (zero allocations inside the render loop)
    std::vector<float> stereoScratch(static_cast<size_t>(bufferFrameCount) * 2, 0.0f);

    // Prime initial buffer with silence
    BYTE* primeData = nullptr;
    if (SUCCEEDED(renderClient->GetBuffer(bufferFrameCount, &primeData))) {
        renderClient->ReleaseBuffer(bufferFrameCount, AUDCLNT_BUFFERFLAGS_SILENT);
    }

    if (m_stopRequested.load(std::memory_order_acquire)) {
        ::CloseHandle(bufferReadyEvent);
        signalInit(false, L"Audio engine start canceled.");
        return SessionOutcome::Stopped;
    }

    hr = audioClient->Start();
    if (FAILED(hr)) {
        ::CloseHandle(bufferReadyEvent);
        outError = FormatHResult(L"IAudioClient::Start failed", hr);
        signalInit(false, outError);
        return SessionOutcome::Failed;
    }

    // Boost thread scheduling class for real-time audio
    DWORD mmcssTaskIndex = 0;
    HANDLE mmcssHandle = ::AvSetMmThreadCharacteristicsW(L"Pro Audio", &mmcssTaskIndex);

    SetLastError(L"");
    m_running.store(true, std::memory_order_release);
    signalInit(true, L"");

    HANDLE waitHandles[3]{};
    DWORD waitCount = 0;
    DWORD deviceChangedResult = WAIT_FAILED;
    DWORD bufferReadyResult = WAIT_FAILED;
    waitHandles[waitCount++] = static_cast<HANDLE>(m_stopEvent);
    if (deviceChangedEvent != nullptr) {
        deviceChangedResult = WAIT_OBJECT_0 + waitCount;
        waitHandles[waitCount++] = static_cast<HANDLE>(deviceChangedEvent);
    }
    bufferReadyResult = WAIT_OBJECT_0 + waitCount;
    waitHandles[waitCount++] = bufferReadyEvent;

    SessionOutcome outcome = SessionOutcome::Stopped;

    while (!m_stopRequested.load(std::memory_order_acquire)) {
        const DWORD waitRes = ::WaitForMultipleObjects(waitCount, waitHandles, FALSE, 250);
        if (waitRes == WAIT_OBJECT_0) {
            outcome = SessionOutcome::Stopped;
            break;
        }
        if (deviceChangedEvent != nullptr && waitRes == deviceChangedResult) {
            outcome = SessionOutcome::DeviceInvalidated;
            break;
        }
        if (waitRes != bufferReadyResult) {
            continue;
        }

        UINT32 paddingFrames = 0;
        hr = audioClient->GetCurrentPadding(&paddingFrames);
        if (FAILED(hr)) {
            if (hr == AUDCLNT_E_DEVICE_INVALIDATED || hr == AUDCLNT_E_SERVICE_NOT_RUNNING) {
                outcome = SessionOutcome::DeviceInvalidated;
            } else {
                outError = FormatHResult(L"IAudioClient::GetCurrentPadding failed", hr);
                outcome = SessionOutcome::Failed;
            }
            break;
        }
        if (paddingFrames >= bufferFrameCount) {
            continue;
        }

        const UINT32 framesToWrite = bufferFrameCount - paddingFrames;
        BYTE* dstBuffer = nullptr;
        hr = renderClient->GetBuffer(framesToWrite, &dstBuffer);
        if (FAILED(hr) || dstBuffer == nullptr) {
            if (hr == AUDCLNT_E_DEVICE_INVALIDATED || hr == AUDCLNT_E_SERVICE_NOT_RUNNING) {
                outcome = SessionOutcome::DeviceInvalidated;
            } else {
                outError = FormatHResult(L"IAudioRenderClient::GetBuffer failed", hr);
                outcome = SessionOutcome::Failed;
            }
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

        hr = renderClient->ReleaseBuffer(framesToWrite, 0);
        if (FAILED(hr)) {
            if (hr == AUDCLNT_E_DEVICE_INVALIDATED || hr == AUDCLNT_E_SERVICE_NOT_RUNNING) {
                outcome = SessionOutcome::DeviceInvalidated;
            } else {
                outError = FormatHResult(L"IAudioRenderClient::ReleaseBuffer failed", hr);
                outcome = SessionOutcome::Failed;
            }
            break;
        }
    }

    audioClient->Stop();
    if (mmcssHandle != nullptr) {
        ::AvRevertMmThreadCharacteristics(mmcssHandle);
    }
    ::CloseHandle(bufferReadyEvent);
    m_running.store(false, std::memory_order_release);
    return outcome;
}

void WasapiAudioEngine::RenderThreadProc() {
    const HRESULT comHr = ::CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool uninitCom = SUCCEEDED(comHr);

    HANDLE deviceChangedEvent = ::CreateEventW(nullptr, FALSE, FALSE, nullptr);
    winrt::com_ptr<IMMDeviceEnumerator> enumerator;
    winrt::com_ptr<DefaultDeviceNotificationClient> notificationClient;
    bool callbackRegistered = false;

    if (deviceChangedEvent != nullptr) {
        const HRESULT enumHr = ::CoCreateInstance(
            __uuidof(MMDeviceEnumerator),
            nullptr,
            CLSCTX_ALL,
            IID_PPV_ARGS(enumerator.put()));
        if (SUCCEEDED(enumHr) && enumerator) {
            notificationClient.attach(new DefaultDeviceNotificationClient(deviceChangedEvent));
            if (SUCCEEDED(enumerator->RegisterEndpointNotificationCallback(notificationClient.get()))) {
                callbackRegistered = true;
            }
        }
    }

    bool isInitial = true;
    while (!m_stopRequested.load(std::memory_order_acquire)) {
        std::wstring sessionErr;
        const SessionOutcome outcome = RunAudioSession(
            isInitial,
            enumerator.get(),
            deviceChangedEvent,
            sessionErr);
        isInitial = false;

        if (outcome == SessionOutcome::Stopped || m_stopRequested.load(std::memory_order_acquire)) {
            break;
        }

        // Audio device was disconnected/switched (or no output device ready yet): wait and retry
        SetLastError(outcome == SessionOutcome::DeviceInvalidated
            ? L"Audio device changed — reconnecting..."
            : (sessionErr.empty() ? L"Audio output disconnected — retrying..." : sessionErr));

        const DWORD delayMs = (outcome == SessionOutcome::DeviceInvalidated) ? 250 : 1000;
        if (deviceChangedEvent != nullptr) {
            HANDLE retryHandles[2] = { static_cast<HANDLE>(m_stopEvent), deviceChangedEvent };
            const DWORD waitRes = ::WaitForMultipleObjects(2, retryHandles, FALSE, delayMs);
            if (waitRes == WAIT_OBJECT_0) {
                break;
            }
        } else {
            if (::WaitForSingleObject(static_cast<HANDLE>(m_stopEvent), delayMs) == WAIT_OBJECT_0) {
                break;
            }
        }
    }

    if (notificationClient) {
        notificationClient->DetachEvent();
        if (callbackRegistered && enumerator) {
            enumerator->UnregisterEndpointNotificationCallback(notificationClient.get());
        }
        notificationClient = nullptr;
    }
    enumerator = nullptr;
    if (deviceChangedEvent != nullptr) {
        ::CloseHandle(deviceChangedEvent);
    }

    m_running.store(false, std::memory_order_release);
    if (uninitCom) {
        ::CoUninitialize();
    }
}

} // namespace theremin::app
