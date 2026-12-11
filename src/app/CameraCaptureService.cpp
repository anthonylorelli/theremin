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
    m_running.store(false, std::memory_order_release);
    if (m_frameReader != nullptr) {
        try {
            m_frameReader.FrameArrived(m_frameArrivedToken);
            m_frameReader.Close();
        } catch (...) {}
        m_frameReader = nullptr;
    }
    if (m_mediaCapture != nullptr) {
        try {
            m_mediaCapture.Close();
        } catch (...) {}
        m_mediaCapture = nullptr;
    }
}

winrt::hstring CameraCaptureService::GetLastError() const {
    std::lock_guard<std::mutex> lock(m_errorMutex);
    return m_lastError;
}

IAsyncOperation<DeviceInformationCollection> CameraCaptureService::EnumerateCamerasAsync() {
    return DeviceInformation::FindAllAsync(DeviceClass::VideoCapture);
}

IAsyncOperation<bool> CameraCaptureService::StartAsync(winrt::hstring deviceId, FrameCallback callback) {
    co_await StopAsync();

    {
        std::lock_guard<std::mutex> lock(m_errorMutex);
        m_lastError = L"";
    }
    m_callback = std::move(callback);

    bool failed = false;
    winrt::hstring failureMsg;

    try {
        MediaCapture capture;
        MediaCaptureInitializationSettings settings;
        settings.StreamingCaptureMode(StreamingCaptureMode::Video);
        settings.MemoryPreference(MediaCaptureMemoryPreference::Cpu);
        settings.SharingMode(MediaCaptureSharingMode::ExclusiveControl);
        if (!deviceId.empty()) {
            settings.VideoDeviceId(deviceId);
        }

        co_await capture.InitializeAsync(settings);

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
            capture.Close();
            std::lock_guard<std::mutex> lock(m_errorMutex);
            m_lastError = L"Selected camera does not expose a Color video stream.";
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
        }

        auto reader = co_await capture.CreateFrameReaderAsync(colorSource, MediaEncodingSubtypes::Bgra8());
        reader.AcquisitionMode(MediaFrameReaderAcquisitionMode::Realtime);

        m_mediaCapture = std::move(capture);
        m_frameReader = std::move(reader);
        m_frameArrivedToken = m_frameReader.FrameArrived({ this, &CameraCaptureService::OnFrameArrived });

        const auto status = co_await m_frameReader.StartAsync();
        if (status != MediaFrameReaderStartStatus::Success) {
            failed = true;
            failureMsg = L"Unable to start webcam stream (another app may be using the camera, or Windows camera privacy is disabled).";
        } else {
            m_running.store(true, std::memory_order_release);
            co_return true;
        }
    } catch (winrt::hresult_error const& ex) {
        failed = true;
        failureMsg = L"Webcam initialization failed: " + ex.message();
    } catch (...) {
        failed = true;
        failureMsg = L"Unexpected error while opening webcam.";
    }

    if (failed) {
        co_await StopAsync();
        std::lock_guard<std::mutex> lock(m_errorMutex);
        m_lastError = failureMsg;
    }
    co_return false;
}

IAsyncAction CameraCaptureService::StopAsync() {
    m_running.store(false, std::memory_order_release);

    if (m_frameReader != nullptr) {
        try {
            m_frameReader.FrameArrived(m_frameArrivedToken);
            co_await m_frameReader.StopAsync();
            m_frameReader.Close();
        } catch (...) {}
        m_frameReader = nullptr;
    }

    if (m_mediaCapture != nullptr) {
        try {
            m_mediaCapture.Close();
        } catch (...) {}
        m_mediaCapture = nullptr;
    }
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
        std::atomic<bool>& flag;
        ~ScopeReset() { flag.store(false, std::memory_order_release); }
    } resetGuard{ m_processingFrame };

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
                const int dstStride = w * 4;

                m_mirroredBuffer.resize(static_cast<size_t>(dstStride) * static_cast<size_t>(h));
                theremin::core::MirrorBgraHorizontal(
                    srcBytes + plane.StartIndex,
                    srcStride,
                    m_mirroredBuffer.data(),
                    dstStride,
                    w,
                    h);

                if (m_callback) {
                    m_callback(m_mirroredBuffer.data(), w, h, dstStride);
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
