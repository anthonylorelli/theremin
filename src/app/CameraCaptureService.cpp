#include "pch.h"
#include "CameraCaptureService.h"

#include "../core/ImageOps.h"

#include <MemoryBuffer.h>
#include <winrt/Windows.Devices.Enumeration.h>
#include <winrt/Windows.Graphics.Imaging.h>
#include <winrt/Windows.Media.MediaProperties.h>

#include <cmath>

namespace theremin::app {

using namespace winrt::Windows::Devices::Enumeration;
using namespace winrt::Windows::Foundation;
using namespace winrt::Windows::Graphics::Imaging;
using namespace winrt::Windows::Media::Capture;
using namespace winrt::Windows::Media::Capture::Frames;
using namespace winrt::Windows::Media::MediaProperties;

CameraCaptureService::~CameraCaptureService() {
    Shutdown();
}

void CameraCaptureService::DrainInFlightFrame() noexcept {
    std::unique_lock<std::mutex> lock(m_processingWaitMutex);
    m_processingCv.wait(lock, [this] {
        return !m_processingFrame.load(std::memory_order_acquire);
    });
}

void CameraCaptureService::Shutdown() {
    m_operationEpoch.fetch_add(1, std::memory_order_acq_rel);
    m_running.store(false, std::memory_order_release);

    MediaFrameReader reader{ nullptr };
    winrt::event_token token{};
    MediaCapture capture{ nullptr };
    {
        std::lock_guard<std::mutex> lock(m_stateMutex);
        reader = std::move(m_frameReader);
        token = m_frameArrivedToken;
        m_frameArrivedToken = {};
        capture = std::move(m_mediaCapture);
    }

    if (reader != nullptr) {
        try {
            reader.FrameArrived(token);
            reader.Close();
        } catch (...) {}
    }

    DrainInFlightFrame();

    if (capture != nullptr) {
        try {
            capture.Close();
        } catch (...) {}
    }

    {
        std::lock_guard<std::mutex> lock(m_stateMutex);
        m_callback = nullptr;
    }
}

winrt::hstring CameraCaptureService::GetLastError() const {
    std::lock_guard<std::mutex> lock(m_errorMutex);
    return m_lastError;
}

IAsyncOperation<DeviceInformationCollection> CameraCaptureService::EnumerateCamerasAsync() {
    return DeviceInformation::FindAllAsync(DeviceClass::VideoCapture);
}

IAsyncAction CameraCaptureService::StopCurrentReaderAsync() {
    auto self = shared_from_this();
    self->m_running.store(false, std::memory_order_release);

    MediaFrameReader reader{ nullptr };
    winrt::event_token token{};
    MediaCapture capture{ nullptr };
    {
        std::lock_guard<std::mutex> lock(self->m_stateMutex);
        reader = std::move(self->m_frameReader);
        token = self->m_frameArrivedToken;
        self->m_frameArrivedToken = {};
        capture = std::move(self->m_mediaCapture);
    }

    if (reader != nullptr) {
        try {
            reader.FrameArrived(token);
            co_await reader.StopAsync();
            reader.Close();
        } catch (...) {}
    }

    self->DrainInFlightFrame();

    if (capture != nullptr) {
        try {
            capture.Close();
        } catch (...) {}
    }
}

IAsyncOperation<bool> CameraCaptureService::StartAsync(winrt::hstring deviceId, FrameCallback callback) {
    auto self = shared_from_this();
    const uint64_t myEpoch = self->m_operationEpoch.fetch_add(1, std::memory_order_acq_rel) + 1;

    co_await self->StopCurrentReaderAsync();

    if (self->m_operationEpoch.load(std::memory_order_acquire) != myEpoch) {
        co_return false;
    }

    {
        std::lock_guard<std::mutex> lock(self->m_errorMutex);
        self->m_lastError = L"";
    }

    bool failed = false;
    winrt::hstring failureMsg;

    MediaCapture capture{ nullptr };
    MediaFrameReader reader{ nullptr };
    winrt::event_token token{};

    auto cleanupLocal = [&]() {
        if (reader != nullptr) {
            try {
                if (token.value != 0) {
                    reader.FrameArrived(token);
                    token = {};
                }
                reader.Close();
            } catch (...) {}
            reader = nullptr;
        }
        if (capture != nullptr) {
            try {
                capture.Close();
            } catch (...) {}
            capture = nullptr;
        }
    };

    try {
        capture = MediaCapture();
        MediaCaptureInitializationSettings settings;
        settings.StreamingCaptureMode(StreamingCaptureMode::Video);
        settings.MemoryPreference(MediaCaptureMemoryPreference::Cpu);
        settings.SharingMode(MediaCaptureSharingMode::ExclusiveControl);
        if (!deviceId.empty()) {
            settings.VideoDeviceId(deviceId);
        }

        co_await capture.InitializeAsync(settings);
        if (self->m_operationEpoch.load(std::memory_order_acquire) != myEpoch) {
            cleanupLocal();
            co_return false;
        }

        // Locate a color video frame source
        MediaFrameSource colorSource{ nullptr };
        for (auto const& kvp : capture.FrameSources()) {
            auto source = kvp.Value();
            if (source.Info().SourceKind() == MediaFrameSourceKind::Color) {
                colorSource = source;
                break;
            }
        }

        if (colorSource == nullptr) {
            cleanupLocal();
            std::lock_guard<std::mutex> lock(self->m_errorMutex);
            self->m_lastError = L"Selected camera does not expose a Color video stream.";
            co_return false;
        }

        // Prefer ~640x480 @ 30 FPS for crisp preview and fast real-time hand tracking
        MediaFrameFormat bestFormat{ nullptr };
        double bestScore = 1e9;
        for (auto const& fmt : colorSource.SupportedFormats()) {
            auto videoFmt = fmt.VideoFormat();
            if (videoFmt == nullptr) {
                continue;
            }
            const uint32_t w = videoFmt.Width();
            const uint32_t h = videoFmt.Height();
            if (w < 320 || h < 240 || w > 1280) {
                continue;
            }
            const auto rate = fmt.FrameRate();
            const uint32_t denom = rate.Denominator();
            const double fps = (denom > 0)
                ? static_cast<double>(rate.Numerator()) / static_cast<double>(denom)
                : 0.0;
            if (fps < 15.0) {
                continue;
            }
            const double resPenalty = std::abs(static_cast<double>(w) - 640.0) +
                                      std::abs(static_cast<double>(h) - 480.0);
            const double fpsPenalty = std::abs(fps - 30.0) * 8.0;
            const double score = resPenalty + fpsPenalty;
            if (score < bestScore) {
                bestScore = score;
                bestFormat = fmt;
            }
        }

        if (bestFormat != nullptr) {
            try {
                co_await colorSource.SetFormatAsync(bestFormat);
            } catch (...) {
                // Keep camera's default format if driver rejects format switch
            }
            if (self->m_operationEpoch.load(std::memory_order_acquire) != myEpoch) {
                cleanupLocal();
                co_return false;
            }
        }

        reader = co_await capture.CreateFrameReaderAsync(colorSource, MediaEncodingSubtypes::Bgra8());
        if (self->m_operationEpoch.load(std::memory_order_acquire) != myEpoch) {
            cleanupLocal();
            co_return false;
        }
        reader.AcquisitionMode(MediaFrameReaderAcquisitionMode::Realtime);

        std::weak_ptr<CameraCaptureService> weakSelf = self;
        token = reader.FrameArrived(
            [weakSelf](MediaFrameReader const& sender, MediaFrameArrivedEventArgs const& args) {
                if (auto locked = weakSelf.lock()) {
                    locked->OnFrameArrived(sender, args);
                }
            });

        bool supersededBeforeInstall = false;
        {
            std::lock_guard<std::mutex> lock(self->m_stateMutex);
            if (self->m_operationEpoch.load(std::memory_order_acquire) != myEpoch) {
                supersededBeforeInstall = true;
            } else {
                self->m_callback = std::move(callback);
                self->m_mediaCapture = capture;
                self->m_frameReader = reader;
                self->m_frameArrivedToken = token;
                self->m_running.store(true, std::memory_order_release);
            }
        }
        if (supersededBeforeInstall) {
            cleanupLocal();
            co_return false;
        }

        const auto status = co_await reader.StartAsync();
        if (self->m_operationEpoch.load(std::memory_order_acquire) != myEpoch) {
            // Only detach member state if this epoch's objects are still installed;
            // never stop or clear m_running for a newer active camera epoch.
            bool stillInstalled = false;
            {
                std::lock_guard<std::mutex> lock(self->m_stateMutex);
                if (self->m_frameReader == reader) {
                    self->m_frameReader = nullptr;
                    self->m_frameArrivedToken = {};
                    stillInstalled = true;
                }
                if (self->m_mediaCapture == capture) {
                    self->m_mediaCapture = nullptr;
                    stillInstalled = true;
                }
                if (stillInstalled) {
                    self->m_running.store(false, std::memory_order_release);
                }
            }
            if (reader != nullptr) {
                try {
                    if (token.value != 0) {
                        reader.FrameArrived(token);
                        token = {};
                    }
                    co_await reader.StopAsync();
                    reader.Close();
                } catch (...) {}
                reader = nullptr;
            }
            if (stillInstalled) {
                self->DrainInFlightFrame();
            }
            if (capture != nullptr) {
                try {
                    capture.Close();
                } catch (...) {}
                capture = nullptr;
            }
            co_return false;
        }

        if (status != MediaFrameReaderStartStatus::Success) {
            failed = true;
            failureMsg = L"Unable to start webcam stream (another app may be using the camera, or Windows camera privacy is disabled).";
        } else {
            co_return true;
        }
    } catch (winrt::hresult_error const& ex) {
        {
            std::lock_guard<std::mutex> lock(self->m_stateMutex);
            bool detached = false;
            if (self->m_frameReader == reader) {
                self->m_frameReader = nullptr;
                self->m_frameArrivedToken = {};
                detached = true;
            }
            if (self->m_mediaCapture == capture) {
                self->m_mediaCapture = nullptr;
                detached = true;
            }
            if (detached) {
                self->m_running.store(false, std::memory_order_release);
            }
        }
        cleanupLocal();
        failed = true;
        failureMsg = L"Webcam initialization failed: " + ex.message();
    } catch (...) {
        {
            std::lock_guard<std::mutex> lock(self->m_stateMutex);
            bool detached = false;
            if (self->m_frameReader == reader) {
                self->m_frameReader = nullptr;
                self->m_frameArrivedToken = {};
                detached = true;
            }
            if (self->m_mediaCapture == capture) {
                self->m_mediaCapture = nullptr;
                detached = true;
            }
            if (detached) {
                self->m_running.store(false, std::memory_order_release);
            }
        }
        cleanupLocal();
        failed = true;
        failureMsg = L"Unexpected error while opening webcam.";
    }

    if (failed) {
        if (self->m_operationEpoch.load(std::memory_order_acquire) == myEpoch) {
            co_await self->StopCurrentReaderAsync();
            std::lock_guard<std::mutex> lock(self->m_errorMutex);
            self->m_lastError = failureMsg;
        }
    }
    co_return false;
}

IAsyncAction CameraCaptureService::StopAsync() {
    auto self = shared_from_this();
    self->m_operationEpoch.fetch_add(1, std::memory_order_acq_rel);
    co_await self->StopCurrentReaderAsync();
    std::lock_guard<std::mutex> lock(self->m_stateMutex);
    self->m_callback = nullptr;
}

void CameraCaptureService::OnFrameArrived(
    MediaFrameReader const& sender,
    MediaFrameArrivedEventArgs const&) {
    if (!m_running.load(std::memory_order_acquire)) {
        return;
    }

    // Non-blocking frame drop if the previous frame is still running inference
    bool expected = false;
    if (!m_processingFrame.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        return;
    }

    struct ScopeReset {
        CameraCaptureService* service;
        ~ScopeReset() {
            {
                std::lock_guard<std::mutex> lock(service->m_processingWaitMutex);
                service->m_processingFrame.store(false, std::memory_order_release);
            }
            service->m_processingCv.notify_all();
        }
    } resetGuard{ this };

    // Re-check after setting m_processingFrame so DrainInFlightFrame() can never miss this invocation
    if (!m_running.load(std::memory_order_acquire)) {
        return;
    }

    FrameCallback callbackCopy;
    {
        std::lock_guard<std::mutex> lock(m_stateMutex);
        callbackCopy = m_callback;
    }

    try {
        auto frameRef = sender.TryAcquireLatestFrame();
        if (frameRef == nullptr) {
            return;
        }

        auto videoFrame = frameRef.VideoMediaFrame();
        if (videoFrame == nullptr) {
            frameRef.Close();
            return;
        }

        SoftwareBitmap rawBitmap = videoFrame.SoftwareBitmap();
        if (rawBitmap == nullptr) {
            frameRef.Close();
            return;
        }

        SoftwareBitmap bgraBitmap{ nullptr };
        bool ownsConverted = false;
        if (rawBitmap.BitmapPixelFormat() == BitmapPixelFormat::Bgra8 &&
            rawBitmap.BitmapAlphaMode() == BitmapAlphaMode::Premultiplied) {
            bgraBitmap = rawBitmap;
        } else {
            bgraBitmap = SoftwareBitmap::Convert(
                rawBitmap,
                BitmapPixelFormat::Bgra8,
                BitmapAlphaMode::Premultiplied);
            ownsConverted = true;
        }

        {
            auto buffer = bgraBitmap.LockBuffer(BitmapBufferAccessMode::Read);
            auto plane = buffer.GetPlaneDescription(0);
            auto reference = buffer.CreateReference();

            auto byteAccess = reference.as<::Windows::Foundation::IMemoryBufferByteAccess>();
            uint8_t* srcBytes = nullptr;
            uint32_t capacity = 0;
            if (SUCCEEDED(byteAccess->GetBuffer(&srcBytes, &capacity)) && srcBytes != nullptr) {
                const int w = plane.Width;
                const int h = plane.Height;
                const int srcStride = plane.Stride;
                const int startIdx = plane.StartIndex;

                if (w > 0 && h > 0 && startIdx >= 0 && srcStride >= w * 4) {
                    const uint64_t requiredBytes =
                        static_cast<uint64_t>(startIdx) +
                        static_cast<uint64_t>(h - 1) * static_cast<uint64_t>(srcStride) +
                        static_cast<uint64_t>(w) * 4u;
                    if (requiredBytes <= static_cast<uint64_t>(capacity)) {
                        const int dstStride = w * 4;
                        m_mirroredBuffer.resize(static_cast<size_t>(dstStride) * static_cast<size_t>(h));
                        theremin::core::MirrorBgraHorizontal(
                            srcBytes + startIdx,
                            srcStride,
                            m_mirroredBuffer.data(),
                            dstStride,
                            w,
                            h);

                        if (callbackCopy && m_running.load(std::memory_order_acquire)) {
                            callbackCopy(m_mirroredBuffer.data(), w, h, dstStride);
                        }
                    }
                }
            }
            reference.Close();
            buffer.Close();
        }

        if (ownsConverted) {
            bgraBitmap.Close();
        }
        rawBitmap.Close();
        frameRef.Close();
    } catch (...) {
        // Swallow transient camera frame glitches cleanly
    }
}

} // namespace theremin::app
