#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

#include <winrt/Windows.Devices.Enumeration.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Media.Capture.Frames.h>
#include <winrt/Windows.Media.Capture.h>

namespace theremin::app {

/// Captures live webcam video via WinRT `MediaCapture` + `MediaFrameReader` and delivers
/// horizontally mirrored BGRA8 frames to a consumer callback without blocking the UI thread.
class CameraCaptureService {
public:
    using FrameCallback = std::function<void(
        const uint8_t* mirroredBgra,
        int width,
        int height,
        int strideBytes)>;

    CameraCaptureService() = default;
    ~CameraCaptureService();

    CameraCaptureService(const CameraCaptureService&) = delete;
    CameraCaptureService& operator=(const CameraCaptureService&) = delete;

    /// Enumerates all available video capture devices asynchronously.
    static winrt::Windows::Foundation::IAsyncOperation<winrt::Windows::Devices::Enumeration::DeviceInformationCollection>
    EnumerateCamerasAsync();

    /// Starts streaming from `deviceId` (or the default camera if empty).
    winrt::Windows::Foundation::IAsyncOperation<bool> StartAsync(
        winrt::hstring deviceId,
        FrameCallback callback);

    /// Stops frame reading and releases the camera cleanly.
    winrt::Windows::Foundation::IAsyncAction StopAsync();

    bool IsRunning() const noexcept { return m_running.load(std::memory_order_acquire); }
    winrt::hstring GetLastError() const;

private:
    void OnFrameArrived(
        winrt::Windows::Media::Capture::Frames::MediaFrameReader const& sender,
        winrt::Windows::Media::Capture::Frames::MediaFrameArrivedEventArgs const& args);

    winrt::Windows::Media::Capture::MediaCapture m_mediaCapture{ nullptr };
    winrt::Windows::Media::Capture::Frames::MediaFrameReader m_frameReader{ nullptr };
    winrt::event_token m_frameArrivedToken{};

    FrameCallback m_callback;
    std::vector<uint8_t> m_mirroredBuffer;
    std::atomic<bool> m_running{ false };
    std::atomic<bool> m_processingFrame{ false };

    mutable std::mutex m_errorMutex;
    winrt::hstring m_lastError;
};

} // namespace theremin::app
