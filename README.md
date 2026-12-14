# Theremin Studio (WinUI 3 / C++/WinRT)

A native Windows **WinUI 3 / C++/WinRT** virtual theremin driven by real-time webcam hand tracking and a low-latency **WASAPI** audio synthesizer.

## Features

- **Hybrid Webcam Hand Tracking**
  - **ONNX Runtime + DirectML GPU** (`OnnxHandTracker`): Runs the two-stage Apache-2.0 MediaPipe Palm Detection (`192×192`) + 21-point Hand Pose Estimation (`224×224`) ONNX pipeline with automatic CPU fallback when DirectML is unavailable.
  - **Built-in C++ CV Fallback** (`FallbackCvHandTracker`): Works out of the box with zero external model downloads using YCbCr skin likelihood, motion energy, spatial cluster filtering, and optional one-click background calibration.
  - **Mouse / Touch Practice Mode**: Click and drag directly on the playfield to play without a webcam.
  - **One-Euro Smoothing Filter**: Eliminates hand jitter on sustained notes while preserving snappy vibrato and fast glissandos.
- **Low-Latency Real-Time Synthesizer (`ThereminSynth` + `WasapiAudioEngine`)**
  - Event-driven shared-mode WASAPI playback on an MMCSS `Pro Audio` thread with lock-free atomic controls and zero allocations in the audio loop.
  - Five voices: **Classic Theremin** (volume-reactive heterodyne harmonics), **Pure Sine**, **Warm Triangle**, **Cello Saw** (PolyBLEP + warm low-pass filter), and **Ethereal Pad** (detuned stereo chorus).
  - Configurable pitch ranges (**Bass C2–C5**, **Classic C3–C6**, **Soprano C4–C7**, **Concert Wide C2–C6**), auto-vibrato (depth & rate), and stereo Schroeder reverb.
  - Optional **Pitch Assist (Scale Snap)** with 9 scales (`Continuous`, `Chromatic`, `Major`, `Natural Minor`, `Pentatonic Major`, `Pentatonic Minor`, `Blues`, `Dorian`, `Whole Tone`), root key selector, and blendable strength (`0–100%`).
- **Dark-Studio WinUI 3 HUD**
  - Mirrored live webcam viewport (`WriteableBitmap`) with pixel-aligned 21-point hand skeletons, glowing virtual **Volume Loop** and **Pitch Antenna** field halos, musical note + cents tuning gauge, real-time 60 Hz oscilloscope, and `M` quick-mute shortcut.

## How to Play

```text
+-------------------------------------------------------------------+
|  LEFT ZONE (Volume Loop)        |     RIGHT ZONE (Pitch Antenna)  |
|                                 |                             ||  |
|     ▲ Raise left hand = Louder  |   Move right hand closer ►  ||  |
|                                 |         = Higher Pitch      ||  |
|     ▼ Lower left hand = Quiet   |                             ||  |
|   (===) Volume Loop             |       Pitch Antenna ────────┘   |
+-------------------------------------------------------------------+
```

- **Two-Hand Mode (default)**: Left hand height controls volume; right hand horizontal proximity to the right antenna controls pitch.
- **Single-Hand Mode**: Toggle **Single-Hand Mode** in the sidebar to control both pitch (`X`) and volume (`Y`) with one hand.
- **Mute Shortcut**: Press **`M`** (or click **Audio Live / Muted**) at any time.

## Prerequisites (Windows)

- **Windows 10 (version 2004 / build 19041) or Windows 11** (x64 or ARM64)
- **Visual Studio 2022** (v143 toolset) or **Visual Studio 2026** (v145 toolset) with:
  - *Desktop development with C++*
  - *Windows 10/11 SDK*
  - *(Optional)* *Windows application development* (for Visual Studio XAML designer/tooling; not required to build)
- *(Optional)* Webcam with **Windows Settings → Privacy & security → Camera** access enabled for desktop apps (the app falls back to **Mouse / Touch Practice** automatically if no camera is found).

## Quick Start

### 1. (Optional) Download MediaPipe ONNX Models

The app runs immediately out of the box using the **Built-in CV** tracker or **Mouse Practice**, and upgrades automatically to **21-point ONNX DirectML GPU** tracking once the two Apache-2.0 ONNX models (~11 MB total) are downloaded:

```powershell
powershell -ExecutionPolicy Bypass -File .\scripts\Download-Models.ps1
```

### 2. Build & Run

**Visual Studio:**
1. Open `Theremin.sln`.
2. Select **`Release`** (or **`Debug`**) and **`x64`** (or **`ARM64`**).
3. Press **F5** (unpackaged self-contained app — no MSIX signing certificate or separate Windows App Runtime install required).

**Command Line (Developer PowerShell for VS):**
```powershell
# x64
msbuild Theremin.sln /t:Restore /p:Configuration=Release /p:Platform=x64
msbuild Theremin.sln /p:Configuration=Release /p:Platform=x64 /m
.\x64\Release\Theremin.exe

# ARM64 (Windows on Arm)
msbuild Theremin.sln /t:Restore /p:Configuration=Release /p:Platform=ARM64
msbuild Theremin.sln /p:Configuration=Release /p:Platform=ARM64 /m
.\ARM64\Release\Theremin.exe
```

> **Note:** If Visual Studio's *Windows application development* (UWP/Windows Store C++) workload is installed, MSBuild places the output in a project subfolder: `.\<Platform>\Release\Theremin\Theremin.exe`.

## Architecture

```text
├── Theremin.sln                        # Visual Studio solution (x64 / ARM64)
├── CMakeLists.txt                      # Cross-platform build for core DSP & vision tests
├── scripts/
│   └── Download-Models.ps1             # Fetches OpenCV Zoo MediaPipe ONNX models
├── models/
│   └── README.md                       # Model placement instructions
├── src/
│   ├── core/                           # Pure ISO C++20 (platform-independent, unit-tested)
│   │   ├── ThereminMath.h              # Pitch/volume curves, scale quantizer, One-Euro filter
│   │   ├── ThereminSynth.h/.cpp        # Lock-free multi-waveform DSP synth + stereo reverb
│   │   ├── HandTrackingTypes.h         # Hand landmarks, skeleton topology, HandThereminMapper
│   │   ├── ImageOps.h/.cpp             # Mirroring, letterbox, SSD decoding, NMS, affine warp
│   │   └── FallbackCvHandTracker.h/.cpp# Zero-dependency YCbCr skin + motion + BG sub tracker
│   └── app/                            # Unpackaged WinUI 3 / C++/WinRT application
│       ├── Theremin.vcxproj            # Windows App SDK 1.7 + C++/WinRT + ONNX DirectML
│       ├── WasapiAudioEngine.h/.cpp    # Real-time event-driven WASAPI Pro Audio output
│       ├── OnnxHandTracker.h/.cpp      # ONNX Runtime DirectML/CPU MediaPipe 2-stage pipeline
│       ├── CameraCaptureService.h/.cpp # WinRT MediaCapture + MediaFrameReader BGRA8 stream
│       ├── MainWindow.xaml/.h/.cpp     # Live mirrored stage, HUD canvas, oscilloscope & deck
│       ├── App.xaml/.h/.cpp            # WinUI 3 application entry point
│       ├── Project.idl                 # WinRT runtimeclass metadata
│       └── app.manifest                # PerMonitorV2 DPI manifest
└── tests/
    └── CoreTests.cpp                   # Unit tests for math, DSP, ONNX geometry & CV tracker
```

## Running Core Unit Tests

The platform-independent `src/core/` DSP and vision math library can be compiled and tested with CMake on Windows or Linux:

```bash
cmake -S . -B build-core
cmake --build build-core --config Release
ctest --test-dir build-core -C Release --output-on-failure
```