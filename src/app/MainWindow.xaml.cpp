#include "pch.h"
#include "MainWindow.xaml.h"
#if __has_include("MainWindow.g.cpp")
#include "MainWindow.g.cpp"
#endif

#include "../core/ThereminMath.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace winrt::Theremin::implementation
{
    using namespace winrt::Microsoft::UI::Dispatching;
    using namespace winrt::Microsoft::UI::Xaml;
    using namespace winrt::Microsoft::UI::Xaml::Controls;
    using namespace winrt::Microsoft::UI::Xaml::Controls::Primitives;
    using namespace winrt::Microsoft::UI::Xaml::Input;
    using namespace winrt::Microsoft::UI::Xaml::Media;
    using namespace winrt::Microsoft::UI::Xaml::Media::Imaging;
    using namespace winrt::Microsoft::UI::Xaml::Shapes;
    using namespace winrt::Windows::Foundation;
    using namespace winrt::Windows::UI;
    using namespace theremin::core;

    namespace
    {
        winrt::hstring Utf8ToHString(const std::string& utf8)
        {
            if (utf8.empty())
            {
                return L"";
            }
            const int needed = ::MultiByteToWideChar(
                CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
            if (needed <= 0)
            {
                return L"";
            }
            std::wstring wide(static_cast<size_t>(needed), L'\0');
            ::MultiByteToWideChar(
                CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), wide.data(), needed);
            return winrt::hstring(wide);
        }

        const wchar_t* BackendDisplayName(TrackingBackend backend) noexcept
        {
            switch (backend)
            {
                case TrackingBackend::OnnxDirectML: return L"ONNX DirectML GPU";
                case TrackingBackend::OnnxCpu:      return L"ONNX Runtime CPU";
                case TrackingBackend::BuiltInCV:    return L"Built-in CV";
                case TrackingBackend::MouseVirtual: return L"Mouse Practice";
                default:                            return L"Standby";
            }
        }
    } // namespace

    MainWindow::MainWindow()
        : m_synth(std::make_shared<ThereminSynth>(48000)),
          m_audioEngine(std::make_unique<theremin::app::WasapiAudioEngine>(m_synth)),
          m_tracker(std::make_shared<theremin::app::OnnxHandTracker>()),
          m_camera(std::make_shared<theremin::app::CameraCaptureService>())
    {
        InitializeComponent();

        Title(L"Theremin Studio — WinUI 3 Hand-Tracking Synthesizer");
        try
        {
            AppWindow().Resize({ 1340, 820 });
        }
        catch (...) {}

        Closed({ this, &MainWindow::OnWindowClosed });

        InitializeHudVisuals();
        InitializeOscilloscope();

        m_uiInitialized = true;
        SyncSynthFromControls();

        // Load MediaPipe ONNX models asynchronously so startup stays responsive
        LoadModelsAsync(false);

        // Start low-latency WASAPI audio engine immediately
        std::wstring audioErr;
        if (m_audioEngine->Start(audioErr))
        {
            m_lastAudioRunning = true;
            m_lastAudioSampleRate = m_audioEngine->GetSampleRate();
            wchar_t srBuf[64]{};
            swprintf_s(srBuf, L"WASAPI %u Hz", m_lastAudioSampleRate);
            SampleRateText().Text(srBuf);
        }
        else
        {
            m_lastAudioRunning = false;
            m_lastAudioSampleRate = m_audioEngine->GetSampleRate();
            m_lastAudioError = audioErr;
            SampleRateText().Text(L"WASAPI Waiting...");
            AudioLedDot().Fill(m_audioDisconnectedBrush);
            StageStatusText().Text(audioErr.c_str());
        }

        // Start 60 Hz UI refresh timer for webcam texture upload, vector HUD, oscilloscope, and telemetry
        m_uiTimer = DispatcherQueue().CreateTimer();
        m_uiTimer.Interval(std::chrono::milliseconds(16));
        m_uiTimer.Tick({ this, &MainWindow::OnUiTimerTick });
        m_uiTimer.Start();
    }

    MainWindow::~MainWindow()
    {
        m_closing.store(true, std::memory_order_release);
        if (m_uiTimer != nullptr)
        {
            m_uiTimer.Stop();
        }
        if (m_camera)
        {
            m_camera->Shutdown();
        }
        if (m_audioEngine)
        {
            m_audioEngine->Stop();
        }
    }

    void MainWindow::OnWindowClosed(IInspectable const&, WindowEventArgs const&)
    {
        m_closing.store(true, std::memory_order_release);
        if (m_uiTimer != nullptr)
        {
            m_uiTimer.Stop();
            m_uiTimer = nullptr;
        }
        if (m_camera)
        {
            m_camera->Shutdown();
        }
        if (m_audioEngine)
        {
            m_audioEngine->Stop();
        }
    }

    void MainWindow::RootGrid_Loaded(IInspectable const&, RoutedEventArgs const&)
    {
        LayoutStaticStageGuides();
        RefreshCameraListAsync();
    }

    void MainWindow::RootGrid_KeyDown(IInspectable const&, KeyRoutedEventArgs const& e)
    {
        if (e.Key() == winrt::Windows::System::VirtualKey::M)
        {
            const bool nextMuted = !m_synth->IsMuted();
            ApplyMuteState(nextMuted);
            e.Handled(true);
        }
    }

    void MainWindow::InitializeHudVisuals()
    {
        auto canvas = HudCanvas();

        // Dashed vertical center divider separating Left (Volume) and Right (Pitch) zones
        m_centerDivider = Line();
        m_centerDivider.Stroke(SolidColorBrush(Color{ 80, 148, 163, 184 }));
        m_centerDivider.StrokeThickness(1.5);
        DoubleCollection dashes;
        dashes.Append(6.0);
        dashes.Append(6.0);
        m_centerDivider.StrokeDashArray(dashes);
        canvas.Children().Append(m_centerDivider);

        // Virtual Volume Loop (left edge, cyan)
        m_volumeFieldHalo = Ellipse();
        m_volumeFieldHalo.Fill(SolidColorBrush(Color{ 28, 56, 189, 248 }));
        m_volumeFieldHalo.Stroke(SolidColorBrush(Color{ 90, 56, 189, 248 }));
        m_volumeFieldHalo.StrokeThickness(1.5);
        canvas.Children().Append(m_volumeFieldHalo);

        m_volumeLoopRing = Ellipse();
        m_volumeLoopRing.Width(68.0);
        m_volumeLoopRing.Height(22.0);
        m_volumeLoopRing.Stroke(SolidColorBrush(Color{ 235, 56, 189, 248 }));
        m_volumeLoopRing.StrokeThickness(3.5);
        m_volumeLoopRing.Fill(SolidColorBrush(Color{ 30, 56, 189, 248 }));
        canvas.Children().Append(m_volumeLoopRing);

        // Virtual Pitch Antenna (right edge, amber/gold)
        m_pitchFieldHalo = Ellipse();
        m_pitchFieldHalo.Fill(SolidColorBrush(Color{ 24, 245, 158, 11 }));
        m_pitchFieldHalo.Stroke(SolidColorBrush(Color{ 95, 245, 158, 11 }));
        m_pitchFieldHalo.StrokeThickness(1.5);
        canvas.Children().Append(m_pitchFieldHalo);

        m_pitchAntennaRod = Rectangle();
        m_pitchAntennaRod.Width(8.0);
        m_pitchAntennaRod.RadiusX(4.0);
        m_pitchAntennaRod.RadiusY(4.0);
        m_pitchAntennaRod.Fill(SolidColorBrush(Color{ 240, 245, 158, 11 }));
        canvas.Children().Append(m_pitchAntennaRod);

        auto buildHandVisuals = [&](HandVisualGroup& group, Color primaryColor, Color jointColor)
        {
            SolidColorBrush boneBrush(primaryColor);
            SolidColorBrush jointBrush(jointColor);
            SolidColorBrush boxStroke(Color{ 140, primaryColor.R, primaryColor.G, primaryColor.B });
            SolidColorBrush reticleFill(Color{ 55, primaryColor.R, primaryColor.G, primaryColor.B });

            group.bbox = Rectangle();
            group.bbox.Stroke(boxStroke);
            group.bbox.StrokeThickness(1.5);
            group.bbox.RadiusX(8.0);
            group.bbox.RadiusY(8.0);
            group.bbox.Visibility(Visibility::Collapsed);
            canvas.Children().Append(group.bbox);

            group.bones.reserve(kHandSkeletonEdges.size());
            for (size_t i = 0; i < kHandSkeletonEdges.size(); ++i)
            {
                Line bone;
                bone.Stroke(boneBrush);
                bone.StrokeThickness(2.2);
                bone.Visibility(Visibility::Collapsed);
                group.bones.push_back(bone);
                canvas.Children().Append(bone);
            }

            group.joints.reserve(21);
            for (size_t i = 0; i < 21; ++i)
            {
                Ellipse joint;
                joint.Width(6.0);
                joint.Height(6.0);
                joint.Fill(jointBrush);
                joint.Visibility(Visibility::Collapsed);
                group.joints.push_back(joint);
                canvas.Children().Append(joint);
            }

            group.reticleOuter = Ellipse();
            group.reticleOuter.Width(34.0);
            group.reticleOuter.Height(34.0);
            group.reticleOuter.Stroke(boneBrush);
            group.reticleOuter.StrokeThickness(2.5);
            group.reticleOuter.Fill(reticleFill);
            group.reticleOuter.Visibility(Visibility::Collapsed);
            canvas.Children().Append(group.reticleOuter);

            group.reticleCore = Ellipse();
            group.reticleCore.Width(10.0);
            group.reticleCore.Height(10.0);
            group.reticleCore.Fill(jointBrush);
            group.reticleCore.Visibility(Visibility::Collapsed);
            canvas.Children().Append(group.reticleCore);
        };

        // Left / Volume hand = Cyan; Right / Pitch hand = Amber Gold
        buildHandVisuals(m_volumeHandVisuals, Color{ 235, 56, 189, 248 }, Color{ 255, 224, 242, 254 });
        buildHandVisuals(m_pitchHandVisuals,  Color{ 235, 245, 158, 11 },  Color{ 255, 254, 243, 199 });

        // Pre-allocate telemetry brushes to avoid per-tick WinRT allocations
        m_inTuneBrush = SolidColorBrush(Color{ 255, 34, 197, 94 });
        m_outOfTuneBrush = SolidColorBrush(Color{ 255, 245, 158, 11 });
        m_audioLiveBrush = SolidColorBrush(Color{ 255, 34, 197, 94 });
        m_audioMutedBrush = SolidColorBrush(Color{ 255, 239, 68, 68 });
        m_audioDisconnectedBrush = SolidColorBrush(Color{ 255, 245, 158, 11 });
        m_tuningMarkerInTune = false;
        TuningMarker().Fill(m_outOfTuneBrush);
    }

    void MainWindow::InitializeOscilloscope()
    {
        auto pts = ScopePolyline().Points();
        pts.Clear();
        for (size_t i = 0; i < ThereminSynth::kOscilloscopeSamples; ++i)
        {
            pts.Append(Point{ static_cast<float>(i), 40.0f });
        }
    }

    void MainWindow::LayoutStaticStageGuides()
    {
        const double w = HudCanvas().ActualWidth();
        const double h = HudCanvas().ActualHeight();
        if (w < 40.0 || h < 40.0)
        {
            return;
        }

        // Clip HudCanvas so expanding antenna field halos never bleed outside the playfield border
        RectangleGeometry clipRect;
        clipRect.Rect(Rect{ 0.0f, 0.0f, static_cast<float>(w), static_cast<float>(h) });
        HudCanvas().Clip(clipRect);

        const bool singleHand = SingleHandToggle().IsOn() ||
            (static_cast<TrackingModePreference>(m_trackingPreference.load()) == TrackingModePreference::MousePractice);

        m_centerDivider.Visibility(singleHand ? Visibility::Collapsed : Visibility::Visible);
        m_centerDivider.X1(w * 0.5);
        m_centerDivider.Y1(48.0);
        m_centerDivider.X2(w * 0.5);
        m_centerDivider.Y2(h - 48.0);

        // Pitch Antenna positioned along right edge
        const double antennaHeight = (std::max)(80.0, h * 0.64);
        const double antennaTop = (h - antennaHeight) * 0.5;
        const double antennaX = w - 26.0;
        m_pitchAntennaRod.Height(antennaHeight);
        Canvas::SetLeft(m_pitchAntennaRod, antennaX);
        Canvas::SetTop(m_pitchAntennaRod, antennaTop);

        // Volume Loop positioned near bottom-left edge (classic theremin volume loop)
        const double loopX = 20.0;
        const double loopY = h - 78.0;
        Canvas::SetLeft(m_volumeLoopRing, loopX);
        Canvas::SetTop(m_volumeLoopRing, loopY);
    }

    void MainWindow::HudCanvas_SizeChanged(IInspectable const&, SizeChangedEventArgs const&)
    {
        LayoutStaticStageGuides();
    }

    void MainWindow::ScopeCanvas_SizeChanged(IInspectable const&, SizeChangedEventArgs const&)
    {
        const double w = ScopeCanvas().ActualWidth();
        const double h = ScopeCanvas().ActualHeight();
        ScopeZeroLine().X1(0.0);
        ScopeZeroLine().X2(w);
        ScopeZeroLine().Y1(h * 0.5);
        ScopeZeroLine().Y2(h * 0.5);
    }

    void MainWindow::ApplyMuteState(bool muted)
    {
        m_synth->SetMuted(muted);
        MuteToggleButton().IsChecked(muted);
        MuteButtonLabel().Text(muted ? L"Muted" : L"Audio Live");
        const bool audioOk = m_audioEngine && m_audioEngine->IsRunning();
        AudioLedDot().Fill(muted
            ? m_audioMutedBrush
            : (audioOk ? m_audioLiveBrush : m_audioDisconnectedBrush));
    }

    void MainWindow::MuteToggleButton_Click(IInspectable const&, RoutedEventArgs const&)
    {
        if (!m_uiInitialized) return;
        bool muted = false;
        if (auto checked = MuteToggleButton().IsChecked())
        {
            muted = checked.Value();
        }
        ApplyMuteState(muted);
    }

    winrt::fire_and_forget MainWindow::RefreshCameraListAsync()
    {
        auto weakThis = get_weak();
        winrt::Windows::Devices::Enumeration::DeviceInformationCollection devices{ nullptr };
        winrt::hstring enumError;
        try
        {
            devices = co_await theremin::app::CameraCaptureService::EnumerateCamerasAsync();
        }
        catch (winrt::hresult_error const& ex)
        {
            enumError = L"Webcam enumeration failed: " + ex.message();
        }
        catch (...)
        {
            enumError = L"Unexpected error while enumerating webcams.";
        }

        auto strongThis = weakThis.get();
        if (!strongThis || strongThis->m_closing.load(std::memory_order_acquire))
        {
            co_return;
        }

        if (devices == nullptr)
        {
            strongThis->m_initialCameraAutoStartPending = false;
            strongThis->StageStatusText().Text(enumError);
            co_return;
        }

        winrt::hstring prevSelectedId;
        const int prevIdx = strongThis->CameraComboBox().SelectedIndex();
        if (prevIdx >= 0 && static_cast<size_t>(prevIdx) < strongThis->m_cameraDeviceIds.size())
        {
            prevSelectedId = strongThis->m_cameraDeviceIds[static_cast<size_t>(prevIdx)];
        }

        struct PopulateGuard
        {
            bool& flag;
            ~PopulateGuard() { flag = false; }
        };

        strongThis->m_populatingCameras = true;
        int restoredIndex = 0;
        {
            PopulateGuard guard{ strongThis->m_populatingCameras };
            strongThis->m_cameraDeviceIds.clear();
            strongThis->CameraComboBox().Items().Clear();

            for (auto const& dev : devices)
            {
                if (!prevSelectedId.empty() && dev.Id() == prevSelectedId)
                {
                    restoredIndex = static_cast<int>(strongThis->m_cameraDeviceIds.size());
                }
                strongThis->m_cameraDeviceIds.push_back(dev.Id());
                strongThis->CameraComboBox().Items().Append(winrt::box_value(dev.Name()));
            }

            if (!strongThis->m_cameraDeviceIds.empty())
            {
                strongThis->CameraComboBox().SelectedIndex(restoredIndex);
                if (!strongThis->m_cameraTransitionInProgress)
                {
                    strongThis->CameraToggleButton().IsEnabled(true);
                }
            }
            else
            {
                strongThis->CameraComboBox().PlaceholderText(L"No webcam detected — use Mouse Practice");
                if (!strongThis->m_cameraTransitionInProgress)
                {
                    strongThis->CameraToggleButton().IsEnabled(false);
                }
            }
        }

        const bool shouldAutoStart = strongThis->m_initialCameraAutoStartPending;
        strongThis->m_initialCameraAutoStartPending = false;

        if (!strongThis->m_cameraDeviceIds.empty())
        {
            // Automatically start the selected webcam once on initial launch if not already running or in Mouse mode
            if (shouldAutoStart &&
                !strongThis->m_cameraTransitionInProgress &&
                !strongThis->m_camera->IsRunning() &&
                static_cast<TrackingModePreference>(strongThis->m_trackingPreference.load()) !=
                    TrackingModePreference::MousePractice)
            {
                strongThis->StartSelectedCameraAsync();
            }
        }
        else if (shouldAutoStart)
        {
            strongThis->TrackingModeComboBox().SelectedIndex(3); // Switch to Mouse Practice
            strongThis->StageStatusText().Text(
                L"No webcam found — switched to Mouse Practice mode (click & drag on playfield)");
        }
        else
        {
            strongThis->StageStatusText().Text(L"No webcam detected — connect a camera or use Mouse Practice");
        }
    }

    void MainWindow::RefreshCamerasButton_Click(IInspectable const&, RoutedEventArgs const&)
    {
        RefreshCameraListAsync();
    }

    void MainWindow::CameraComboBox_SelectionChanged(IInspectable const&, SelectionChangedEventArgs const&)
    {
        if (!m_uiInitialized || m_populatingCameras) return;
        if (m_camera && m_camera->IsRunning())
        {
            StartSelectedCameraAsync();
        }
    }

    void MainWindow::CameraToggleButton_Click(IInspectable const&, RoutedEventArgs const&)
    {
        ToggleCameraAsync();
    }

    winrt::fire_and_forget MainWindow::ToggleCameraAsync()
    {
        if (m_camera && m_camera->IsRunning())
        {
            StopCameraAsync();
        }
        else
        {
            StartSelectedCameraAsync();
        }
        co_return;
    }

    winrt::fire_and_forget MainWindow::StartSelectedCameraAsync()
    {
        auto weakThis = get_weak();
        auto camera = m_camera;
        const uint64_t opId = ++m_cameraUiOpId;
        m_initialCameraAutoStartPending = false;
        m_cameraTransitionInProgress = true;
        const int idx = CameraComboBox().SelectedIndex();
        winrt::hstring deviceId;
        if (idx >= 0 && static_cast<size_t>(idx) < m_cameraDeviceIds.size())
        {
            deviceId = m_cameraDeviceIds[static_cast<size_t>(idx)];
        }

        CameraToggleButton().IsEnabled(false);
        CameraToggleButton().Content(winrt::box_value(L"Starting..."));
        StageStatusText().Text(L"Opening webcam stream...");

        const bool started = co_await camera->StartAsync(
            deviceId,
            [weakThis](const uint8_t* bgra, int w, int h, int stride)
            {
                if (auto self = weakThis.get())
                {
                    self->OnCameraFrameReceived(bgra, w, h, stride);
                }
            });

        auto strongThis = weakThis.get();
        if (!strongThis ||
            strongThis->m_closing.load(std::memory_order_acquire) ||
            strongThis->m_cameraUiOpId != opId)
        {
            co_return;
        }

        strongThis->m_cameraTransitionInProgress = false;
        if (started)
        {
            strongThis->CameraToggleButton().IsEnabled(true);
            strongThis->CameraToggleButton().Content(winrt::box_value(L"Stop Webcam"));
            strongThis->PracticeHintPanel().Visibility(Visibility::Collapsed);
            strongThis->StageStatusText().Text(
                L"Webcam live — hold left hand up for volume, right hand near pitch antenna");
        }
        else
        {
            strongThis->CameraToggleButton().IsEnabled(!strongThis->m_cameraDeviceIds.empty());
            strongThis->CameraToggleButton().Content(winrt::box_value(L"Start Webcam"));
            strongThis->PracticeHintPanel().Visibility(Visibility::Visible);
            strongThis->ClearVideoSurface();
            const auto err = camera->GetLastError();
            if (!err.empty())
            {
                strongThis->StageStatusText().Text(err);
            }
        }
    }

    winrt::fire_and_forget MainWindow::StopCameraAsync()
    {
        auto weakThis = get_weak();
        auto camera = m_camera;
        const uint64_t opId = ++m_cameraUiOpId;
        m_initialCameraAutoStartPending = false;
        m_cameraTransitionInProgress = true;
        CameraToggleButton().IsEnabled(false);
        co_await camera->StopAsync();

        auto strongThis = weakThis.get();
        if (!strongThis ||
            strongThis->m_closing.load(std::memory_order_acquire) ||
            strongThis->m_cameraUiOpId != opId)
        {
            co_return;
        }

        strongThis->m_cameraTransitionInProgress = false;
        strongThis->CameraToggleButton().IsEnabled(!strongThis->m_cameraDeviceIds.empty());
        strongThis->CameraToggleButton().Content(winrt::box_value(L"Start Webcam"));
        strongThis->PracticeHintPanel().Visibility(Visibility::Visible);
        strongThis->ClearVideoSurface();
        strongThis->StageStatusText().Text(L"Webcam stopped — start webcam or switch to Mouse Practice");
    }

    void MainWindow::OnCameraFrameReceived(
        const uint8_t* mirroredBgra,
        int width,
        int height,
        int strideBytes)
    {
        if (m_closing.load(std::memory_order_acquire) ||
            mirroredBgra == nullptr ||
            width <= 0 ||
            height <= 0 ||
            strideBytes < width * 4)
        {
            return;
        }

        const auto now = std::chrono::steady_clock::now();
        double dtSec = 1.0 / 30.0;
        {
            std::lock_guard<std::mutex> lock(m_frameMutex);
            if (m_lastCameraFrameTime.time_since_epoch().count() != 0)
            {
                dtSec = std::chrono::duration<double>(now - m_lastCameraFrameTime).count();
            }
            m_lastCameraFrameTime = now;
        }

        const auto pref = static_cast<TrackingModePreference>(
            m_trackingPreference.load(std::memory_order_relaxed));

        TrackingFrameResult tracking;
        ThereminControlOutput control;
        if (pref != TrackingModePreference::MousePractice)
        {
            tracking = m_tracker->ProcessFrame(mirroredBgra, width, height, strideBytes, pref);
            {
                std::lock_guard<std::mutex> mapperLock(m_mapperMutex);
                control = m_mapper.Update(tracking, dtSec);
            }
            // Re-check preference so an in-flight frame cannot override a fresh switch to MousePractice
            if (static_cast<TrackingModePreference>(m_trackingPreference.load(std::memory_order_relaxed)) !=
                TrackingModePreference::MousePractice)
            {
                // Update synthesizer directly from camera thread for minimum audio latency
                m_synth->SetHandControl(control.normalizedPitch, control.normalizedVolume);
            }
        }

        std::lock_guard<std::mutex> lock(m_frameMutex);
        const size_t byteCount = static_cast<size_t>(width) * static_cast<size_t>(height) * 4;
        m_latestBgra.resize(byteCount);
        if (strideBytes == width * 4)
        {
            std::memcpy(m_latestBgra.data(), mirroredBgra, byteCount);
        }
        else
        {
            for (int y = 0; y < height; ++y)
            {
                std::memcpy(
                    m_latestBgra.data() + static_cast<size_t>(y) * static_cast<size_t>(width) * 4,
                    mirroredBgra + static_cast<size_t>(y) * static_cast<size_t>(strideBytes),
                    static_cast<size_t>(width) * 4);
            }
        }
        m_frameWidth = width;
        m_frameHeight = height;
        m_hasNewVideoFrame = true;

        if (pref != TrackingModePreference::MousePractice &&
            static_cast<TrackingModePreference>(m_trackingPreference.load(std::memory_order_relaxed)) !=
                TrackingModePreference::MousePractice)
        {
            m_latestTracking = std::move(tracking);
            m_latestControl = control;
        }

        if (dtSec > 0.001 && dtSec < 1.0)
        {
            const double instFps = 1.0 / dtSec;
            m_smoothedFps = (m_smoothedFps <= 0.1) ? instFps : (0.88 * m_smoothedFps + 0.12 * instFps);
        }
    }

    void MainWindow::TrackingModeComboBox_SelectionChanged(IInspectable const&, SelectionChangedEventArgs const&)
    {
        if (!m_uiInitialized) return;
        const int idx = TrackingModeComboBox().SelectedIndex();
        if (idx < 0 || idx > 3) return;

        const auto pref = static_cast<TrackingModePreference>(idx);
        m_trackingPreference.store(static_cast<int32_t>(pref), std::memory_order_relaxed);
        {
            std::lock_guard<std::mutex> mapperLock(m_mapperMutex);
            m_mapper.Reset();
        }

        const bool mouseMode = (pref == TrackingModePreference::MousePractice);
        LeftZoneLabel().Text(mouseMode
            ? L"VERTICAL (UP / DOWN) • VOLUME"
            : (SingleHandToggle().IsOn()
                ? L"SINGLE HAND • Y = VOLUME"
                : L"LEFT HAND • VOLUME (UP / DOWN)"));
        RightZoneLabel().Text(mouseMode
            ? L"HORIZONTAL (LEFT / RIGHT) • PITCH"
            : (SingleHandToggle().IsOn()
                ? L"SINGLE HAND • X = PITCH"
                : L"RIGHT HAND • PITCH ANTENNA (LEFT / RIGHT)"));

        if (mouseMode)
        {
            // Clear stale webcam hand overlays and silence audio until pointer press
            m_pointerActive = false;
            {
                std::lock_guard<std::mutex> frameLock(m_frameMutex);
                m_latestTracking = {};
                m_latestTracking.activeBackend = TrackingBackend::MouseVirtual;
                m_latestTracking.statusText = "Mouse / Touch Practice";
                m_latestControl.normalizedVolume = 0.0;
                m_latestControl.pitchHandActive = false;
                m_latestControl.volumeHandActive = false;
            }
            m_synth->SetHandControl(0.5, 0.0);

            StageStatusText().Text(
                L"Mouse Practice active — hold left mouse button & move across the playfield to play");
            if (!m_camera->IsRunning())
            {
                PracticeHintPanel().Visibility(Visibility::Visible);
                PracticeHintSubtext().Text(
                    L"Click and drag anywhere on the stage: Left ↔ Right = Pitch, Bottom ↕ Top = Volume");
            }
        }
        else
        {
            m_pointerActive = false;
            m_synth->SetHandControl(0.5, 0.0);
        }

        LayoutStaticStageGuides();
    }

    void MainWindow::SingleHandToggle_Toggled(IInspectable const&, RoutedEventArgs const&)
    {
        if (!m_uiInitialized) return;
        const bool single = SingleHandToggle().IsOn();
        {
            std::lock_guard<std::mutex> mapperLock(m_mapperMutex);
            m_mapper.SetSingleHandMode(single);
            m_mapper.Reset();
        }

        if (static_cast<TrackingModePreference>(m_trackingPreference.load()) != TrackingModePreference::MousePractice)
        {
            LeftZoneLabel().Text(single ? L"SINGLE HAND • Y = VOLUME" : L"LEFT HAND • VOLUME (UP / DOWN)");
            RightZoneLabel().Text(single ? L"SINGLE HAND • X = PITCH" : L"RIGHT HAND • PITCH ANTENNA (LEFT / RIGHT)");
        }
        LayoutStaticStageGuides();
    }

    void MainWindow::CalibrateBgButton_Click(IInspectable const&, RoutedEventArgs const&)
    {
        m_tracker->RequestCvBackgroundCalibration();
        StageStatusText().Text(
            L"Background calibrated for Built-in CV — move hands into the left/right zones to play");
    }

    winrt::fire_and_forget MainWindow::LoadModelsAsync(bool showStatusBanner)
    {
        if (m_loadingModels)
        {
            co_return;
        }
        m_loadingModels = true;
        ReloadModelsButton().IsEnabled(false);
        ModelInfoText().Text(L"Loading ONNX models...");

        winrt::apartment_context uiThread;
        auto weakThis = get_weak();
        auto tracker = m_tracker;

        co_await winrt::resume_background();
        const bool loaded = tracker->LoadModels();
        const std::string summary = tracker->GetModelStatusSummary();

        co_await uiThread;
        auto strongThis = weakThis.get();
        if (!strongThis || strongThis->m_closing.load(std::memory_order_acquire))
        {
            co_return;
        }

        strongThis->m_loadingModels = false;
        strongThis->ReloadModelsButton().IsEnabled(true);
        strongThis->ModelInfoText().Text(Utf8ToHString(summary));
        if (showStatusBanner)
        {
            strongThis->StageStatusText().Text(loaded
                ? L"ONNX MediaPipe models loaded successfully!"
                : L"ONNX models still missing in models/ — run scripts\\Download-Models.ps1");
        }
    }

    void MainWindow::ReloadModelsButton_Click(IInspectable const&, RoutedEventArgs const&)
    {
        LoadModelsAsync(true);
    }

    void MainWindow::WaveformComboBox_SelectionChanged(IInspectable const&, SelectionChangedEventArgs const&)
    {
        if (!m_uiInitialized) return;
        SyncSynthFromControls();
    }

    void MainWindow::RangeComboBox_SelectionChanged(IInspectable const&, SelectionChangedEventArgs const&)
    {
        if (!m_uiInitialized) return;
        SyncSynthFromControls();
    }

    void MainWindow::ScaleComboBox_SelectionChanged(IInspectable const&, SelectionChangedEventArgs const&)
    {
        if (!m_uiInitialized) return;
        // If user selects a musical scale while assist strength is 0, bump to 75% for immediate feedback
        if (ScaleComboBox().SelectedIndex() > 0 && PitchAssistSlider().Value() < 1.0)
        {
            PitchAssistSlider().Value(75.0);
        }
        SyncSynthFromControls();
    }

    void MainWindow::SynthSlider_ValueChanged(IInspectable const&, RangeBaseValueChangedEventArgs const&)
    {
        if (!m_uiInitialized) return;
        SyncSynthFromControls();
    }

    void MainWindow::SyncSynthFromControls()
    {
        const int wfIdx = (std::max)(0, WaveformComboBox().SelectedIndex());
        m_synth->SetWaveform(static_cast<WaveformType>(wfIdx));

        switch (RangeComboBox().SelectedIndex())
        {
            case 0: m_synth->SetFrequencyRange(65.40639, 523.25113); break;  // C2 - C5
            case 2: m_synth->SetFrequencyRange(261.62557, 2093.00452); break; // C4 - C7
            case 3: m_synth->SetFrequencyRange(65.40639, 1046.50226); break;  // C2 - C6 (4 octaves)
            case 1:
            default: m_synth->SetFrequencyRange(130.81278, 1046.50226); break; // C3 - C6 (Classic)
        }

        const int scaleIdx = (std::max)(0, ScaleComboBox().SelectedIndex());
        const int rootIdx = (std::max)(0, RootNoteComboBox().SelectedIndex());
        m_synth->SetScale(static_cast<ScaleType>(scaleIdx));
        m_synth->SetRootNote(rootIdx);
        m_synth->SetPitchAssist(PitchAssistSlider().Value() / 100.0);

        m_synth->SetMasterVolume(MasterVolumeSlider().Value() / 100.0);
        m_synth->SetVibrato(VibratoDepthSlider().Value(), VibratoRateSlider().Value());
        m_synth->SetReverbMix(ReverbSlider().Value() / 100.0);
    }

    void MainWindow::UpdatePointerPracticeControl(Point pt, bool pressed)
    {
        if (static_cast<TrackingModePreference>(m_trackingPreference.load()) !=
            TrackingModePreference::MousePractice)
        {
            return;
        }

        const double w = HudCanvas().ActualWidth();
        const double h = HudCanvas().ActualHeight();
        if (w < 10.0 || h < 10.0)
        {
            return;
        }

        const float nx = ClampF(static_cast<float>(pt.X / w), 0.0f, 1.0f);
        const float ny = ClampF(static_cast<float>(pt.Y / h), 0.0f, 1.0f);

        TrackingFrameResult res;
        res.activeBackend = TrackingBackend::MouseVirtual;
        res.statusText = "Mouse / Touch Practice";

        if (pressed)
        {
            const double normPitch = Clamp(nx, 0.0, 1.0);
            const double normVol = Clamp(1.0 - ny, 0.0, 1.0);

            res.pitchHand.detected = true;
            res.pitchHand.hasSkeleton = false;
            res.pitchHand.controlPoint = { nx, ny };
            res.pitchHand.confidence = 1.0f;
            res.pitchHand.role = HandRole::PitchRight;

            m_synth->SetHandControl(normPitch, normVol);

            std::lock_guard<std::mutex> lock(m_frameMutex);
            m_latestTracking = res;
            m_latestControl = { normPitch, normVol, true, true };
        }
        else
        {
            double heldPitch = 0.5;
            {
                std::lock_guard<std::mutex> lock(m_frameMutex);
                heldPitch = m_latestControl.normalizedPitch;
                m_latestTracking = res;
                m_latestControl.normalizedVolume = 0.0;
                m_latestControl.pitchHandActive = false;
                m_latestControl.volumeHandActive = false;
            }
            m_synth->SetHandControl(heldPitch, 0.0);
        }
    }

    void MainWindow::HudCanvas_PointerPressed(IInspectable const&, PointerRoutedEventArgs const& e)
    {
        if (static_cast<TrackingModePreference>(m_trackingPreference.load()) !=
            TrackingModePreference::MousePractice)
        {
            return;
        }
        m_pointerActive = true;
        HudCanvas().CapturePointer(e.Pointer());
        UpdatePointerPracticeControl(e.GetCurrentPoint(HudCanvas()).Position(), true);
    }

    void MainWindow::HudCanvas_PointerMoved(IInspectable const&, PointerRoutedEventArgs const& e)
    {
        if (!m_pointerActive) return;
        UpdatePointerPracticeControl(e.GetCurrentPoint(HudCanvas()).Position(), true);
    }

    void MainWindow::HudCanvas_PointerReleased(IInspectable const&, PointerRoutedEventArgs const& e)
    {
        if (!m_pointerActive) return;
        m_pointerActive = false;
        HudCanvas().ReleasePointerCapture(e.Pointer());
        UpdatePointerPracticeControl(e.GetCurrentPoint(HudCanvas()).Position(), false);
    }

    void MainWindow::HudCanvas_PointerCanceled(IInspectable const&, PointerRoutedEventArgs const& e)
    {
        if (!m_pointerActive) return;
        m_pointerActive = false;
        HudCanvas().ReleasePointerCapture(e.Pointer());
        UpdatePointerPracticeControl(e.GetCurrentPoint(HudCanvas()).Position(), false);
    }

    void MainWindow::HudCanvas_PointerCaptureLost(IInspectable const&, PointerRoutedEventArgs const& e)
    {
        if (!m_pointerActive) return;
        m_pointerActive = false;
        UpdatePointerPracticeControl(e.GetCurrentPoint(HudCanvas()).Position(), false);
    }

    void MainWindow::ClearVideoSurface()
    {
        WebcamImage().Source(nullptr);
        m_videoBitmap = nullptr;
        m_bitmapW = 0;
        m_bitmapH = 0;

        const bool mouseMode =
            static_cast<TrackingModePreference>(m_trackingPreference.load(std::memory_order_relaxed)) ==
            TrackingModePreference::MousePractice;
        {
            std::lock_guard<std::mutex> lock(m_frameMutex);
            if (!mouseMode)
            {
                m_latestTracking = {};
                m_latestControl = {};
            }
            m_hasNewVideoFrame = false;
            m_frameWidth = 0;
            m_frameHeight = 0;
            m_smoothedFps = 0.0;
            m_lastCameraFrameTime = {};
        }
        {
            std::lock_guard<std::mutex> mapperLock(m_mapperMutex);
            m_mapper.Reset();
        }
        if (!mouseMode && m_synth)
        {
            m_synth->SetHandControl(0.5, 0.0);
        }
    }

    void MainWindow::UpdateVideoSurface()
    {
        int w = 0;
        int h = 0;
        {
            std::lock_guard<std::mutex> lock(m_frameMutex);
            if (!m_hasNewVideoFrame || m_frameWidth <= 0 || m_frameHeight <= 0)
            {
                return;
            }
            w = m_frameWidth;
            h = m_frameHeight;
            m_uiFrameScratch.swap(m_latestBgra);
            m_hasNewVideoFrame = false;
        }

        if (m_videoBitmap == nullptr || m_bitmapW != w || m_bitmapH != h)
        {
            m_videoBitmap = WriteableBitmap(w, h);
            m_bitmapW = w;
            m_bitmapH = h;
            WebcamImage().Source(m_videoBitmap);
        }
        else if (WebcamImage().Source() == nullptr)
        {
            WebcamImage().Source(m_videoBitmap);
        }

        auto pixelBuffer = m_videoBitmap.PixelBuffer();
        auto byteAccess = pixelBuffer.as<::Windows::Storage::Streams::IBufferByteAccess>();
        uint8_t* dstBytes = nullptr;
        if (SUCCEEDED(byteAccess->Buffer(&dstBytes)) && dstBytes != nullptr)
        {
            const size_t copyBytes = (std::min)(
                m_uiFrameScratch.size(),
                static_cast<size_t>(pixelBuffer.Length()));
            std::memcpy(dstBytes, m_uiFrameScratch.data(), copyBytes);
            m_videoBitmap.Invalidate();
        }
    }

    void MainWindow::UpdateHandVisualGroup(
        HandVisualGroup& group,
        const HandDetection& hand,
        double originX,
        double originY,
        double drawW,
        double drawH)
    {
        auto collapseGroup = [&]()
        {
            group.bbox.Visibility(Visibility::Collapsed);
            group.reticleOuter.Visibility(Visibility::Collapsed);
            group.reticleCore.Visibility(Visibility::Collapsed);
            for (auto& bone : group.bones)
            {
                bone.Visibility(Visibility::Collapsed);
            }
            for (auto& joint : group.joints)
            {
                joint.Visibility(Visibility::Collapsed);
            }
        };

        if (!hand.detected ||
            !std::isfinite(originX) || !std::isfinite(originY) ||
            !std::isfinite(drawW) || !std::isfinite(drawH) ||
            !std::isfinite(hand.controlPoint.x) || !std::isfinite(hand.controlPoint.y))
        {
            collapseGroup();
            return;
        }

        const double cx = originX + static_cast<double>(ClampF(hand.controlPoint.x, 0.0f, 1.0f)) * drawW;
        const double cy = originY + static_cast<double>(ClampF(hand.controlPoint.y, 0.0f, 1.0f)) * drawH;

        group.reticleOuter.Visibility(Visibility::Visible);
        Canvas::SetLeft(group.reticleOuter, cx - 17.0);
        Canvas::SetTop(group.reticleOuter, cy - 17.0);

        group.reticleCore.Visibility(Visibility::Visible);
        Canvas::SetLeft(group.reticleCore, cx - 5.0);
        Canvas::SetTop(group.reticleCore, cy - 5.0);

        const float boxW = hand.boundingBox.Width();
        const float boxH = hand.boundingBox.Height();
        if (std::isfinite(hand.boundingBox.x1) && std::isfinite(hand.boundingBox.y1) &&
            std::isfinite(boxW) && std::isfinite(boxH) &&
            boxW > 0.01f && boxH > 0.01f)
        {
            const double bx = originX + static_cast<double>(ClampF(hand.boundingBox.x1, 0.0f, 1.0f)) * drawW;
            const double by = originY + static_cast<double>(ClampF(hand.boundingBox.y1, 0.0f, 1.0f)) * drawH;
            const double bw = static_cast<double>(ClampF(boxW, 0.0f, 1.0f)) * drawW;
            const double bh = static_cast<double>(ClampF(boxH, 0.0f, 1.0f)) * drawH;
            group.bbox.Width(bw);
            group.bbox.Height(bh);
            Canvas::SetLeft(group.bbox, bx);
            Canvas::SetTop(group.bbox, by);
            group.bbox.Visibility(Visibility::Visible);
        }
        else
        {
            group.bbox.Visibility(Visibility::Collapsed);
        }

        if (hand.hasSkeleton &&
            group.bones.size() >= kHandSkeletonEdges.size() &&
            group.joints.size() >= hand.landmarks.size())
        {
            for (size_t i = 0; i < kHandSkeletonEdges.size(); ++i)
            {
                const auto [a, b] = kHandSkeletonEdges[i];
                const auto& pa = hand.landmarks[static_cast<size_t>(a)];
                const auto& pb = hand.landmarks[static_cast<size_t>(b)];
                if (std::isfinite(pa.x) && std::isfinite(pa.y) &&
                    std::isfinite(pb.x) && std::isfinite(pb.y))
                {
                    group.bones[i].X1(originX + static_cast<double>(ClampF(pa.x, 0.0f, 1.0f)) * drawW);
                    group.bones[i].Y1(originY + static_cast<double>(ClampF(pa.y, 0.0f, 1.0f)) * drawH);
                    group.bones[i].X2(originX + static_cast<double>(ClampF(pb.x, 0.0f, 1.0f)) * drawW);
                    group.bones[i].Y2(originY + static_cast<double>(ClampF(pb.y, 0.0f, 1.0f)) * drawH);
                    group.bones[i].Visibility(Visibility::Visible);
                }
                else
                {
                    group.bones[i].Visibility(Visibility::Collapsed);
                }
            }

            for (size_t i = 0; i < hand.landmarks.size(); ++i)
            {
                const auto& pt = hand.landmarks[i];
                if (std::isfinite(pt.x) && std::isfinite(pt.y))
                {
                    Canvas::SetLeft(group.joints[i], originX + static_cast<double>(ClampF(pt.x, 0.0f, 1.0f)) * drawW - 3.0);
                    Canvas::SetTop(group.joints[i],  originY + static_cast<double>(ClampF(pt.y, 0.0f, 1.0f)) * drawH - 3.0);
                    group.joints[i].Visibility(Visibility::Visible);
                }
                else
                {
                    group.joints[i].Visibility(Visibility::Collapsed);
                }
            }
        }
        else
        {
            for (auto& bone : group.bones)
            {
                bone.Visibility(Visibility::Collapsed);
            }
            for (auto& joint : group.joints)
            {
                joint.Visibility(Visibility::Collapsed);
            }
        }
    }

    void MainWindow::UpdateOscilloscopeVisual()
    {
        const double w = ScopeCanvas().ActualWidth();
        const double h = ScopeCanvas().ActualHeight();
        if (w < 20.0 || h < 10.0)
        {
            return;
        }

        m_synth->CopyOscilloscope(m_scopeScratch);
        auto pts = ScopePolyline().Points();
        if (pts.Size() != ThereminSynth::kOscilloscopeSamples)
        {
            InitializeOscilloscope();
            pts = ScopePolyline().Points();
        }

        const double midY = h * 0.5;
        const double ampScale = h * 0.44;
        const double stepX = w / static_cast<double>(ThereminSynth::kOscilloscopeSamples - 1);

        for (size_t i = 0; i < ThereminSynth::kOscilloscopeSamples; ++i)
        {
            const float x = static_cast<float>(static_cast<double>(i) * stepX);
            const float sample = ClampF(m_scopeScratch[i], -1.0f, 1.0f);
            const float y = static_cast<float>(midY - static_cast<double>(sample) * ampScale);
            pts.SetAt(static_cast<uint32_t>(i), Point{ x, y });
        }
    }

    void MainWindow::OnUiTimerTick(DispatcherQueueTimer const&, IInspectable const&)
    {
        if (m_closing.load(std::memory_order_acquire)) return;

        // Reflect WASAPI disconnect / automatic reconnect transitions in the UI
        if (m_audioEngine)
        {
            const bool audioRunning = m_audioEngine->IsRunning();
            const uint32_t audioSr = m_audioEngine->GetSampleRate();
            const std::wstring audioErr = audioRunning ? std::wstring{} : m_audioEngine->GetLastError();
            if (audioRunning != m_lastAudioRunning ||
                audioSr != m_lastAudioSampleRate ||
                audioErr != m_lastAudioError)
            {
                const bool recoveredFromDisconnected = (!m_lastAudioRunning && audioRunning);
                m_lastAudioRunning = audioRunning;
                m_lastAudioSampleRate = audioSr;
                m_lastAudioError = audioErr;

                if (audioRunning)
                {
                    wchar_t srBuf[64]{};
                    swprintf_s(srBuf, L"WASAPI %u Hz", audioSr);
                    SampleRateText().Text(srBuf);
                    if (!m_synth->IsMuted())
                    {
                        AudioLedDot().Fill(m_audioLiveBrush);
                    }
                    if (recoveredFromDisconnected)
                    {
                        StageStatusText().Text(L"Audio output connected");
                    }
                }
                else
                {
                    SampleRateText().Text(L"WASAPI Reconnecting...");
                    if (!m_synth->IsMuted())
                    {
                        AudioLedDot().Fill(m_audioDisconnectedBrush);
                    }
                    if (!audioErr.empty())
                    {
                        StageStatusText().Text(audioErr.c_str());
                    }
                }
            }
        }

        UpdateVideoSurface();

        TrackingFrameResult tracking;
        ThereminControlOutput control;
        int imgW = 0;
        int imgH = 0;
        double fps = 0.0;
        {
            std::lock_guard<std::mutex> lock(m_frameMutex);
            tracking = m_latestTracking;
            control = m_latestControl;
            imgW = m_frameWidth;
            imgH = m_frameHeight;
            fps = m_smoothedFps;
        }

        // Compute displayed coordinate space: full HudCanvas for MousePractice, or exact
        // Uniform-scaled webcam sub-rectangle so camera hand landmarks align 1:1 with the video.
        const double canvasW = HudCanvas().ActualWidth();
        const double canvasH = HudCanvas().ActualHeight();
        double originX = 0.0;
        double originY = 0.0;
        double drawW = canvasW;
        double drawH = canvasH;
        const bool isMouseVirtual = (tracking.activeBackend == TrackingBackend::MouseVirtual);
        if (!isMouseVirtual && imgW > 0 && imgH > 0 && canvasW > 1.0 && canvasH > 1.0)
        {
            const double scale = (std::min)(
                canvasW / static_cast<double>(imgW),
                canvasH / static_cast<double>(imgH));
            drawW = static_cast<double>(imgW) * scale;
            drawH = static_cast<double>(imgH) * scale;
            originX = (canvasW - drawW) * 0.5;
            originY = (canvasH - drawH) * 0.5;
        }

        UpdateHandVisualGroup(m_volumeHandVisuals, tracking.volumeHand, originX, originY, drawW, drawH);
        UpdateHandVisualGroup(m_pitchHandVisuals,  tracking.pitchHand,  originX, originY, drawW, drawH);

        // Animate Pitch Antenna and Volume Loop electromagnetic field halos
        const double normPitch = Clamp(control.normalizedPitch, 0.0, 1.0);
        const double normVolume = Clamp(control.normalizedVolume, 0.0, 1.0);
        if (canvasW > 40.0 && canvasH > 40.0)
        {
            const double pitchHaloRadius = 26.0 + normPitch * 68.0;
            m_pitchFieldHalo.Width(pitchHaloRadius * 2.0);
            m_pitchFieldHalo.Height(pitchHaloRadius * 2.0);
            Canvas::SetLeft(m_pitchFieldHalo, (canvasW - 22.0) - pitchHaloRadius);
            Canvas::SetTop(m_pitchFieldHalo, (canvasH * 0.5) - pitchHaloRadius);
            m_pitchFieldHalo.Opacity(control.pitchHandActive ? (0.35 + 0.65 * normPitch) : 0.12);

            const double volHaloRadius = 24.0 + normVolume * 58.0;
            m_volumeFieldHalo.Width(volHaloRadius * 2.0);
            m_volumeFieldHalo.Height(volHaloRadius * 1.1);
            Canvas::SetLeft(m_volumeFieldHalo, 54.0 - volHaloRadius);
            Canvas::SetTop(m_volumeFieldHalo, (canvasH - 67.0) - volHaloRadius * 0.55);
            m_volumeFieldHalo.Opacity(control.volumeHandActive ? (0.30 + 0.70 * normVolume) : 0.12);
        }

        // Update Telemetry Header (Note, Hz, Cents, Volume Meter, Backend Badge)
        const SynthTelemetry telemetry = m_synth->GetTelemetry();
        const double safeFreqHz = (std::isfinite(telemetry.currentFrequencyHz) && telemetry.currentFrequencyHz > 0.0)
            ? telemetry.currentFrequencyHz
            : 440.0;
        const NoteInfo note = DescribeFrequency(safeFreqHz);

        NoteNameText().Text(Utf8ToHString(note.name));

        wchar_t freqBuf[64]{};
        swprintf_s(freqBuf, L"%.1f Hz", safeFreqHz);
        FrequencyText().Text(freqBuf);

        const double safeCents = std::isfinite(note.cents) ? note.cents : 0.0;
        wchar_t centsBuf[64]{};
        swprintf_s(centsBuf, L"%+.0f ¢", safeCents);
        CentsText().Text(centsBuf);

        // Map cents [-50, +50] -> marker X [0, 120] on the 130px TuningCanvas
        const double tuningNorm = Clamp((safeCents + 50.0) / 100.0, 0.0, 1.0);
        Canvas::SetLeft(TuningMarker(), tuningNorm * 120.0);
        const bool inTune = std::abs(safeCents) < 8.0;
        if (inTune != m_tuningMarkerInTune)
        {
            m_tuningMarkerInTune = inTune;
            TuningMarker().Fill(inTune ? m_inTuneBrush : m_outOfTuneBrush);
        }

        const double safeGain = Clamp(telemetry.currentGain, 0.0, 1.0);
        const int volPct = static_cast<int>(std::lround(safeGain * 100.0));
        wchar_t volBuf[32]{};
        swprintf_s(volBuf, L"%d%%", volPct);
        VolumePercentText().Text(volBuf);
        VolumeMeterFill().Width(safeGain * 110.0);

        BackendBadgeText().Text(BackendDisplayName(tracking.activeBackend));

        wchar_t perfBuf[64]{};
        swprintf_s(perfBuf, L"%.1f ms • %.0f FPS", tracking.inferenceMs, fps);
        PerfMetricsText().Text(perfBuf);

        UpdateOscilloscopeVisual();
    }
}
