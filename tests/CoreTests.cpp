#include "FallbackCvHandTracker.h"
#include "HandTrackingTypes.h"
#include "ImageOps.h"
#include "ThereminMath.h"
#include "ThereminSynth.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using namespace theremin::core;

int g_testsPassed = 0;

void Expect(bool cond, const std::string& msg) {
    if (!cond) {
        throw std::runtime_error("TEST FAILED: " + msg);
    }
}

void ExpectNear(double actual, double expected, double tol, const std::string& msg) {
    if (std::abs(actual - expected) > tol) {
        std::ostringstream oss;
        oss << "TEST FAILED: " << msg << " (actual=" << actual
            << ", expected=" << expected << ", tol=" << tol << ")";
        throw std::runtime_error(oss.str());
    }
}

void RunTest(const char* name, void (*fn)()) {
    fn();
    ++g_testsPassed;
    std::cout << "  [PASS] " << name << "\n";
}

void TestPitchAndNoteMath() {
    // Exponential mapping: midpoint of 2 octaves (220 Hz .. 880 Hz) must be exact geometric mean 440 Hz
    ExpectNear(NormalizedPitchToFrequency(0.0, 220.0, 880.0), 220.0, 1e-6, "min freq");
    ExpectNear(NormalizedPitchToFrequency(0.5, 220.0, 880.0), 440.0, 1e-6, "mid octave freq");
    ExpectNear(NormalizedPitchToFrequency(1.0, 220.0, 880.0), 880.0, 1e-6, "max freq");
    ExpectNear(FrequencyToNormalizedPitch(440.0, 220.0, 880.0), 0.5, 1e-6, "inverse pitch");

    const NoteInfo a4 = DescribeFrequency(440.0);
    Expect(a4.name == "A4", "440Hz should be A4");
    Expect(a4.midiNote == 69, "440Hz MIDI note 69");
    ExpectNear(a4.cents, 0.0, 1e-3, "440Hz 0 cents");

    const NoteInfo c4 = DescribeFrequency(261.625565);
    Expect(c4.name == "C4", "261.63Hz should be C4");
    Expect(c4.midiNote == 60, "C4 MIDI note 60");

    // Volume curve: deadzone below 0.06, monotonic above
    ExpectNear(NormalizedVolumeToGain(0.0), 0.0, 1e-9, "zero volume");
    ExpectNear(NormalizedVolumeToGain(0.05), 0.0, 1e-9, "deadzone volume");
    Expect(NormalizedVolumeToGain(0.5) > 0.1 && NormalizedVolumeToGain(0.5) < 0.6, "mid volume curve");
    ExpectNear(NormalizedVolumeToGain(1.0), 1.0, 1e-6, "full volume");
}

void TestScaleQuantizer() {
    // C Major: F#4 (MIDI 66) should snap to F4 (65) or G4 (67) with strength = 1.0
    const double fSharp4 = MidiToFrequency(66.0);
    const double snapped = ApplyPitchAssist(fSharp4, ScaleType::Major, 0, 1.0);
    const double snappedMidi = FrequencyToMidi(snapped);
    Expect(std::abs(snappedMidi - 65.0) < 1e-4 || std::abs(snappedMidi - 67.0) < 1e-4,
           "F#4 snaps to F4 or G4 in C Major");

    // Continuous mode must not alter frequency
    ExpectNear(ApplyPitchAssist(453.2, ScaleType::Continuous, 0, 1.0), 453.2, 1e-9, "continuous unchanged");

    // Strength 0.0 must not alter frequency
    ExpectNear(ApplyPitchAssist(453.2, ScaleType::Major, 0, 0.0), 453.2, 1e-9, "zero assist unchanged");

    // Pentatonic minor in A (root = 9): A4 (69) is in scale and must stay exact
    ExpectNear(ApplyPitchAssist(440.0, ScaleType::PentatonicMinor, 9, 1.0), 440.0, 1e-6, "root stays exact");
}

void TestOneEuroFilter() {
    OneEuroFilter filter(1.5, 0.05, 1.0);
    // Steady signal with +/- 0.01 jitter should have significantly attenuated variance
    double maxDev = 0.0;
    for (int i = 0; i < 60; ++i) {
        const double noisy = 0.5 + ((i % 2 == 0) ? 0.01 : -0.01);
        const double out = filter.Filter(noisy, 1.0 / 30.0);
        if (i > 15) {
            maxDev = (std::max)(maxDev, std::abs(out - 0.5));
        }
    }
    Expect(maxDev < 0.004, "OneEuroFilter suppresses high-frequency jitter");

    // Fast step from 0.5 -> 0.9 should converge quickly
    double val = 0.5;
    for (int i = 0; i < 20; ++i) {
        val = filter.Filter(0.9, 1.0 / 30.0);
    }
    Expect(val > 0.87, "OneEuroFilter tracks fast motion quickly");
}

void TestSynthesizerAudio() {
    constexpr uint32_t kSr = 48000;
    ThereminSynth synth(kSr);
    synth.SetWaveform(WaveformType::PureSine);
    synth.SetVibrato(0.0, 5.0);
    synth.SetReverbMix(0.0);
    synth.SetMasterVolume(1.0);
    synth.SetTargetFrequencyAndGain(440.0, 0.9);

    // Warm up smoothing (200 ms)
    std::vector<float> buf(kSr / 5 * 2, 0.0f);
    synth.RenderStereo(buf.data(), kSr / 5);

    // Render 1 second and measure fundamental frequency via positive-going zero crossings
    std::vector<float> measure(kSr * 2, 0.0f);
    synth.RenderStereo(measure.data(), kSr);

    int zeroCrossings = 0;
    float maxAmp = 0.0f;
    for (size_t i = 1; i < kSr; ++i) {
        const float prev = measure[(i - 1) * 2];
        const float curr = measure[i * 2];
        Expect(std::isfinite(curr), "sample is finite");
        maxAmp = (std::max)(maxAmp, std::abs(curr));
        if (prev <= 0.0f && curr > 0.0f) {
            ++zeroCrossings;
        }
    }
    Expect(maxAmp > 0.4f && maxAmp <= 1.0f, "output amplitude in valid range");
    ExpectNear(static_cast<double>(zeroCrossings), 440.0, 2.0, "rendered sine frequency matches 440 Hz");

    // Verify oscilloscope snapshot captured non-zero waveform
    std::array<float, ThereminSynth::kOscilloscopeSamples> scope{};
    synth.CopyOscilloscope(scope);
    float scopePeak = 0.0f;
    for (float s : scope) {
        scopePeak = (std::max)(scopePeak, std::abs(s));
    }
    Expect(scopePeak > 0.3f, "oscilloscope buffer populated");

    // Test all waveforms + reverb for stability (no NaN/Inf, bounded <= 1.0)
    synth.SetReverbMix(0.45);
    synth.SetVibrato(20.0, 6.0);
    for (int wf = 0; wf <= 4; ++wf) {
        synth.SetWaveform(static_cast<WaveformType>(wf));
        synth.RenderStereo(buf.data(), kSr / 10);
        for (size_t i = 0; i < (kSr / 10) * 2; ++i) {
            Expect(std::isfinite(buf[i]) && std::abs(buf[i]) <= 1.0001f, "all waveforms finite & limited");
        }
    }

    // Muting should smoothly decay to silence (with reverb off)
    synth.SetReverbMix(0.0);
    synth.SetMuted(true);
    synth.RenderStereo(buf.data(), kSr / 5);
    float tailPeak = 0.0f;
    for (size_t i = (kSr / 5 - 256) * 2; i < (kSr / 5) * 2; ++i) {
        tailPeak = (std::max)(tailPeak, std::abs(buf[i]));
    }
    Expect(tailPeak < 1e-4f, "muted synth decays to silence");
}

void TestMediaPipeGeometryAndAnchors() {
    const auto anchors = GenerateMediaPipePalmAnchors();
    Expect(anchors.size() == 2016, "MediaPipe palm detector uses exactly 2016 anchors");
    ExpectNear(anchors[0].x, 0.5 / 24.0, 1e-6, "anchor[0].x");
    ExpectNear(anchors[0].y, 0.5 / 24.0, 1e-6, "anchor[0].y");
    ExpectNear(anchors[1152].x, 0.5 / 12.0, 1e-6, "stride-16 first anchor.x");

    // Synthetic BGRA frame 640x480 letterboxed into 192x192 NHWC & NCHW
    const int W = 640, H = 480;
    std::vector<uint8_t> bgra(static_cast<size_t>(W * H * 4), 0);
    for (int i = 0; i < W * H; ++i) {
        bgra[static_cast<size_t>(i) * 4 + 0] = 51;  // B (~0.2)
        bgra[static_cast<size_t>(i) * 4 + 1] = 102; // G (~0.4)
        bgra[static_cast<size_t>(i) * 4 + 2] = 204; // R (~0.8)
        bgra[static_cast<size_t>(i) * 4 + 3] = 255;
    }

    std::vector<float> nhwc;
    const LetterboxMeta meta = PreprocessBgraToPalmTensor(bgra.data(), W, H, W * 4, 192, TensorLayout::NHWC, nhwc);
    Expect(nhwc.size() == 192 * 192 * 3, "NHWC tensor size");
    // Top border row should be zero-padded (480 * (192/640) = 144 -> padTop = 24)
    ExpectNear(nhwc[0], 0.0f, 1e-6, "top letterbox pad is black");
    // Center pixel should be RGB = (0.8, 0.4, 0.2)
    const size_t centerIdx = (96 * 192 + 96) * 3;
    ExpectNear(nhwc[centerIdx + 0], 204.0 / 255.0, 1e-3, "center R");
    ExpectNear(nhwc[centerIdx + 1], 102.0 / 255.0, 1e-3, "center G");
    ExpectNear(nhwc[centerIdx + 2], 51.0 / 255.0, 1e-3, "center B");

    // Test SSD decoding + NMS with two synthetic overlapping detections and one distinct detection
    std::vector<float> reg(2016 * 18, 0.0f);
    std::vector<float> scores(2016, -10.0f);

    // Detection A at anchor 500 (high score)
    scores[500] = 4.0f; // sigmoid ~ 0.982
    reg[500 * 18 + 2] = 40.0f; // bw
    reg[500 * 18 + 3] = 40.0f; // bh

    // Detection B at anchor 501 (same cell -> 100% IoU overlap, lower score, must be suppressed by NMS)
    scores[501] = 2.0f;
    reg[501 * 18 + 2] = 40.0f;
    reg[501 * 18 + 3] = 40.0f;

    // Detection C at anchor 1500 (different location)
    scores[1500] = 3.0f;
    reg[1500 * 18 + 2] = 36.0f;
    reg[1500 * 18 + 3] = 36.0f;

    const auto palms = DecodeMediaPipePalms(reg.data(), scores.data(), anchors, meta, 0.5f, 0.3f, 2);
    Expect(palms.size() == 2, "NMS keeps 2 distinct palms and suppresses overlapping duplicate");
    Expect(palms[0].score > palms[1].score, "palms sorted by descending score");

    // Verify rotated crop forward + inverse projection consistency across rotated hand
    PalmDetection palm;
    palm.bbox = {300.0f, 180.0f, 400.0f, 280.0f};
    // Hand tilted 45 degrees clockwise (middle finger up-right from wrist)
    palm.keypoints[0] = {350.0f, 260.0f}; // wrist
    palm.keypoints[1] = {370.0f, 210.0f};
    palm.keypoints[2] = {390.0f, 220.0f}; // middle MCP
    palm.keypoints[3] = {400.0f, 235.0f};
    palm.keypoints[4] = {405.0f, 250.0f};
    palm.keypoints[5] = {340.0f, 235.0f};
    palm.keypoints[6] = {355.0f, 225.0f};
    palm.score = 0.95f;

    const HandCropTransform crop = ComputeHandCropFromPalm(palm, 224);
    // Projecting crop center (112, 112) must land near the shifted palm center
    const Point2f centerOrig = InverseProjectHandPoint(crop, 112.0f, 112.0f);
    Expect(centerOrig.x > 250.0f && centerOrig.x < 480.0f, "inverse center X in image");
    Expect(centerOrig.y > 120.0f && centerOrig.y < 320.0f, "inverse center Y in image");

    // Verify wrist->middle-MCP vector becomes vertical (pointing UP, -Y) in crop coordinates
    auto forwardToCrop = [&](Point2f p) -> Point2f {
        const float dx = p.x - crop.pivotX;
        const float dy = p.y - crop.pivotY;
        const float rx = crop.cosA * dx + crop.sinA * dy + crop.pivotX;
        const float ry = -crop.sinA * dx + crop.cosA * dy + crop.pivotY;
        const float invScale = static_cast<float>(crop.inputSize) / crop.sideLen;
        return {
            (rx - crop.rotCenterX) * invScale + crop.inputSize * 0.5f,
            (ry - crop.rotCenterY) * invScale + crop.inputSize * 0.5f
        };
    };
    const Point2f uvWrist = forwardToCrop(palm.keypoints[0]);
    const Point2f uvMidMcp = forwardToCrop(palm.keypoints[2]);
    ExpectNear(uvWrist.x, uvMidMcp.x, 1e-3, "rotated hand wrist and middle MCP share X");
    Expect(uvMidMcp.y < uvWrist.y, "rotated hand points vertically upward (-Y)");

    // Round-trip forward -> inverse must recover exact original pixel coordinates
    const Point2f recovered = InverseProjectHandPoint(crop, uvMidMcp.x, uvMidMcp.y);
    ExpectNear(recovered.x, palm.keypoints[2].x, 1e-3, "round-trip X exact");
    ExpectNear(recovered.y, palm.keypoints[2].y, 1e-3, "round-trip Y exact");
}

void TestFallbackCvHandTracker() {
    const int W = 320, H = 240;
    // Neutral cool blue-gray studio wall background
    std::vector<uint8_t> bg(static_cast<size_t>(W * H * 4), 0);
    for (int i = 0; i < W * H; ++i) {
        bg[static_cast<size_t>(i) * 4 + 0] = 65; // B
        bg[static_cast<size_t>(i) * 4 + 1] = 45; // G
        bg[static_cast<size_t>(i) * 4 + 2] = 35; // R
        bg[static_cast<size_t>(i) * 4 + 3] = 255;
    }

    auto drawSkinDisk = [&](std::vector<uint8_t>& img, int cx, int cy, int radius) {
        for (int y = cy - radius; y <= cy + radius; ++y) {
            if (y < 0 || y >= H) continue;
            for (int x = cx - radius; x <= cx + radius; ++x) {
                if (x < 0 || x >= W) continue;
                const int dx = x - cx;
                const int dy = y - cy;
                if (dx * dx + dy * dy <= radius * radius) {
                    const size_t idx = (static_cast<size_t>(y) * W + static_cast<size_t>(x)) * 4;
                    img[idx + 0] = 128; // B
                    img[idx + 1] = 160; // G
                    img[idx + 2] = 216; // R (natural skin tone)
                    img[idx + 3] = 255;
                }
            }
        }
    };

    FallbackCvHandTracker tracker;
    // Empty frame should detect neither hand
    const auto emptyRes = tracker.ProcessFrame(bg.data(), W, H, W * 4);
    Expect(!emptyRes.volumeHand.detected && !emptyRes.pitchHand.detected, "empty room detects no hands");

    // Place left (volume) hand at (x=22%, y=30%) and right (pitch) hand at (x=80%, y=60%)
    std::vector<uint8_t> frame = bg;
    drawSkinDisk(frame, static_cast<int>(0.22 * W), static_cast<int>(0.30 * H), 24);
    drawSkinDisk(frame, static_cast<int>(0.80 * W), static_cast<int>(0.60 * H), 24);

    const auto res = tracker.ProcessFrame(frame.data(), W, H, W * 4);
    Expect(res.volumeHand.detected, "left volume hand detected");
    Expect(res.pitchHand.detected, "right pitch hand detected");
    ExpectNear(res.volumeHand.controlPoint.x, 0.22, 0.05, "left hand X accurate");
    ExpectNear(res.volumeHand.controlPoint.y, 0.30, 0.05, "left hand Y accurate");
    ExpectNear(res.pitchHand.controlPoint.x, 0.80, 0.05, "right hand X accurate");
    ExpectNear(res.pitchHand.controlPoint.y, 0.60, 0.05, "right hand Y accurate");

    // Verify mapper translates those hands into expected high volume (~0.76) and high pitch (~0.70)
    HandThereminMapper mapper;
    const auto ctrl = mapper.Update(res, 1.0 / 30.0);
    Expect(ctrl.volumeHandActive && ctrl.pitchHandActive, "both hands active in mapper");
    Expect(ctrl.normalizedVolume > 0.65, "raised left hand gives high volume");
    Expect(ctrl.normalizedPitch > 0.60, "right hand near pitch antenna gives high pitch");

    // Test background calibration with a non-skin-colored gloved hand!
    tracker.RequestBackgroundCalibration();
    (void)tracker.ProcessFrame(bg.data(), W, H, W * 4);
    Expect(tracker.HasBackgroundCalibration(), "background calibrated");

    std::vector<uint8_t> glovedFrame = bg;
    for (int y = 95; y <= 145; ++y) {
        for (int x = 230; x <= 280; ++x) {
            const size_t idx = (static_cast<size_t>(y) * W + static_cast<size_t>(x)) * 4;
            glovedFrame[idx + 0] = 220; // Bright cyan glove (not skin-colored!)
            glovedFrame[idx + 1] = 220;
            glovedFrame[idx + 2] = 40;
        }
    }
    const auto calRes = tracker.ProcessFrame(glovedFrame.data(), W, H, W * 4);
    Expect(calRes.pitchHand.detected, "calibrated background detects non-skin gloved hand");
    ExpectNear(calRes.pitchHand.controlPoint.x, 255.0 / W, 0.06, "gloved hand X accurate");
}

} // namespace

int main() {
    std::cout << "Running Theremin Core C++20 Test Suite...\n";
    try {
        RunTest("Pitch & Note Math", TestPitchAndNoteMath);
        RunTest("Musical Scale Quantizer", TestScaleQuantizer);
        RunTest("One-Euro Hand Filter", TestOneEuroFilter);
        RunTest("Real-Time DSP Synthesizer", TestSynthesizerAudio);
        RunTest("MediaPipe SSD Anchors, NMS & Rotated Crop Math", TestMediaPipeGeometryAndAnchors);
        RunTest("Fallback CV Hand Tracker & Mapper", TestFallbackCvHandTracker);
        std::cout << "\nAll " << g_testsPassed << " tests passed!\n";
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "\n" << ex.what() << "\n";
        return 1;
    }
}
