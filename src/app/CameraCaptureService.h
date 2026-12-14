#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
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
/// Must be owned via `std::shared_ptr` so async coroutines and frame callbacks remain lifetime-safe.
class CameraCaptureService : public std::enable_shared_from_this<CameraCaptureService> {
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
    /// Supersedes any in-flight start operation cleanly.
    winrt::Windows::Foundation::IAsyncOperation<bool> StartAsync(
        winrt::hstring deviceId,
        FrameCallback callback);

    /// Stops frame reading and releases the camera cleanly.
    winrt::Windows::Foundation::IAsyncAction StopAsync();

    /// Synchronously cancels any in-flight start, closes the camera, and drains any active frame callback.
    void Shutdown();

    bool IsRunning() const noexcept { return m_running.load(std::memory_order_acquire); }
    winrt::hstring GetLastError() const;

private:
    winrt::Windows::Foundation::IAsyncAction StopCurrentReaderAsync();
    void DrainInFlightFrame() noexcept;

    void OnFrameArrived(
        winrt::Windows::Media::Capture::Frames::MediaFrameReader const& sender,
        winrt::Windows::Media::Capture::Frames::MediaFrameArrivedEventArgs const& args);

    std::mutex m_stateMutex;
    winrt::Windows::Media::Capture::MediaCapture m_mediaCapture{ nullptr };
    winrt::Windows::Media::Capture::Frames::MediaFrameReader m_frameReader{ nullptr };
    winrt::event_token m_frameArrivedToken{};

    FrameCallback m_callback;
    std::vector<uint8_t> m_mirroredBuffer;
    std::atomic<bool> m_running{ false };
    std::atomic<bool> m_processingFrame{ false };
    std::atomic<uint64_t> m_operationEpoch{ 0 };
    std::mutex m_processingWaitMutex;
    std::condition_variable m_processingCv;

    mutable std::mutex m_errorMutex;
    winrt::hstring m_lastError;
};

} // namespace theremin::app
