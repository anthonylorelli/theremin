#pragma once

#include "MainWindow.g.h"
#include "pch.h"

#include "../core/HandTrackingTypes.h"
#include "../core/ThereminSynth.h"
#include "CameraCaptureService.h"
#include "OnnxHandTracker.h"
#include "WasapiAudioEngine.h"

#include <array>
#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <vector>

namespace winrt::Theremin::implementation
{
    struct MainWindow : MainWindowT<MainWindow>
    {
        MainWindow();
        ~MainWindow();

        // XAML event handlers
        void RootGrid_Loaded(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::RoutedEventArgs const& e);
        void RootGrid_KeyDown(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::Input::KeyRoutedEventArgs const& e);

        void MuteToggleButton_Click(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::RoutedEventArgs const& e);
        void CameraComboBox_SelectionChanged(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::Controls::SelectionChangedEventArgs const& e);
        void RefreshCamerasButton_Click(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::RoutedEventArgs const& e);
        void CameraToggleButton_Click(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::RoutedEventArgs const& e);
        void TrackingModeComboBox_SelectionChanged(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::Controls::SelectionChangedEventArgs const& e);
        void SingleHandToggle_Toggled(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::RoutedEventArgs const& e);
        void CalibrateBgButton_Click(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::RoutedEventArgs const& e);
        void ReloadModelsButton_Click(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::RoutedEventArgs const& e);

        void WaveformComboBox_SelectionChanged(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::Controls::SelectionChangedEventArgs const& e);
        void RangeComboBox_SelectionChanged(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::Controls::SelectionChangedEventArgs const& e);
        void ScaleComboBox_SelectionChanged(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::Controls::SelectionChangedEventArgs const& e);
        void SynthSlider_ValueChanged(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::Controls::Primitives::RangeBaseValueChangedEventArgs const& e);

        void HudCanvas_SizeChanged(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::SizeChangedEventArgs const& e);
        void ScopeCanvas_SizeChanged(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::SizeChangedEventArgs const& e);

        void HudCanvas_PointerPressed(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const& e);
        void HudCanvas_PointerMoved(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const& e);
        void HudCanvas_PointerReleased(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const& e);
        void HudCanvas_PointerCanceled(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const& e);
        void HudCanvas_PointerCaptureLost(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const& e);

    private:
        struct HandVisualGroup
        {
            std::vector<winrt::Microsoft::UI::Xaml::Shapes::Line> bones;
            std::vector<winrt::Microsoft::UI::Xaml::Shapes::Ellipse> joints;
            winrt::Microsoft::UI::Xaml::Shapes::Rectangle bbox{ nullptr };
            winrt::Microsoft::UI::Xaml::Shapes::Ellipse reticleOuter{ nullptr };
            winrt::Microsoft::UI::Xaml::Shapes::Ellipse reticleCore{ nullptr };
        };

        void InitializeHudVisuals();
        void InitializeOscilloscope();
        void LayoutStaticStageGuides();
        void SyncSynthFromControls();
        void OnWindowClosed(
            winrt::Windows::Foundation::IInspectable const& sender,
            winrt::Microsoft::UI::Xaml::WindowEventArgs const& args);

        winrt::fire_and_forget RefreshCameraListAsync();
        winrt::fire_and_forget ToggleCameraAsync();
        winrt::fire_and_forget StartSelectedCameraAsync();
        winrt::fire_and_forget StopCameraAsync();
        winrt::fire_and_forget LoadModelsAsync(bool showStatusBanner);

        void OnCameraFrameReceived(
            const uint8_t* mirroredBgra,
            int width,
            int height,
            int strideBytes);

        void OnUiTimerTick(
            winrt::Microsoft::UI::Dispatching::DispatcherQueueTimer const& sender,
            winrt::Windows::Foundation::IInspectable const& args);

        void ClearVideoSurface();
        void UpdateVideoSurface();
        void UpdateHandVisualGroup(
            HandVisualGroup& group,
            const theremin::core::HandDetection& hand,
            double originX,
            double originY,
            double drawW,
            double drawH);
        void UpdateOscilloscopeVisual();
        void UpdatePointerPracticeControl(winrt::Windows::Foundation::Point pt, bool pressed);
        void ApplyMuteState(bool muted);

        bool m_uiInitialized = false;
        bool m_populatingCameras = false;
        bool m_loadingModels = false;
        bool m_initialCameraAutoStartPending = true;
        bool m_cameraTransitionInProgress = false;
        uint64_t m_cameraUiOpId = 0;
        std::atomic<bool> m_closing{ false };

        // Audio & Vision subsystems
        std::shared_ptr<theremin::core::ThereminSynth> m_synth;
        std::unique_ptr<theremin::app::WasapiAudioEngine> m_audioEngine;
        std::shared_ptr<theremin::app::OnnxHandTracker> m_tracker;
        std::shared_ptr<theremin::app::CameraCaptureService> m_camera;
        std::mutex m_mapperMutex;
        theremin::core::HandThereminMapper m_mapper;

        std::atomic<int32_t> m_trackingPreference{
            static_cast<int32_t>(theremin::core::TrackingModePreference::AutoOnnxWithCvFallback)
        };

        // Enumerated camera IDs matching CameraComboBox indices
        std::vector<winrt::hstring> m_cameraDeviceIds;

        // Shared latest frame + tracking state (written by camera thread, read by 60 Hz UI timer)
        std::mutex m_frameMutex;
        std::vector<uint8_t> m_latestBgra;
        std::vector<uint8_t> m_uiFrameScratch;
        int m_frameWidth = 0;
        int m_frameHeight = 0;
        bool m_hasNewVideoFrame = false;
        theremin::core::TrackingFrameResult m_latestTracking{};
        theremin::core::ThereminControlOutput m_latestControl{};
        double m_smoothedFps = 0.0;
        std::chrono::steady_clock::time_point m_lastCameraFrameTime{};

        // Mouse / Touch Practice state
        bool m_pointerActive = false;

        // Cached audio status to detect device disconnect/reconnect transitions on the UI timer
        bool m_lastAudioRunning = false;
        uint32_t m_lastAudioSampleRate = 0;
        std::wstring m_lastAudioError;

        // WinUI 3 rendering surfaces & pre-allocated HUD visuals
        winrt::Microsoft::UI::Xaml::Media::Imaging::WriteableBitmap m_videoBitmap{ nullptr };
        int m_bitmapW = 0;
        int m_bitmapH = 0;
        winrt::Microsoft::UI::Dispatching::DispatcherQueueTimer m_uiTimer{ nullptr };

        winrt::Microsoft::UI::Xaml::Media::SolidColorBrush m_inTuneBrush{ nullptr };
        winrt::Microsoft::UI::Xaml::Media::SolidColorBrush m_outOfTuneBrush{ nullptr };
        bool m_tuningMarkerInTune = false;
        winrt::Microsoft::UI::Xaml::Media::SolidColorBrush m_audioLiveBrush{ nullptr };
        winrt::Microsoft::UI::Xaml::Media::SolidColorBrush m_audioMutedBrush{ nullptr };
        winrt::Microsoft::UI::Xaml::Media::SolidColorBrush m_audioDisconnectedBrush{ nullptr };

        winrt::Microsoft::UI::Xaml::Shapes::Line m_centerDivider{ nullptr };
        winrt::Microsoft::UI::Xaml::Shapes::Rectangle m_pitchAntennaRod{ nullptr };
        winrt::Microsoft::UI::Xaml::Shapes::Ellipse m_pitchFieldHalo{ nullptr };
        winrt::Microsoft::UI::Xaml::Shapes::Ellipse m_volumeLoopRing{ nullptr };
        winrt::Microsoft::UI::Xaml::Shapes::Ellipse m_volumeFieldHalo{ nullptr };

        HandVisualGroup m_volumeHandVisuals{};
        HandVisualGroup m_pitchHandVisuals{};
        std::array<float, theremin::core::ThereminSynth::kOscilloscopeSamples> m_scopeScratch{};
    };
}

namespace winrt::Theremin::factory_implementation
{
    struct MainWindow : MainWindowT<MainWindow, implementation::MainWindow>
    {
    };
}
