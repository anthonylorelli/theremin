#include "FallbackCvHandTracker.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdlib>

namespace theremin::core {

FallbackCvHandTracker::FallbackCvHandTracker()
    : m_currRgb(static_cast<size_t>(kWorkW * kWorkH * 3), 0),
      m_prevRgb(static_cast<size_t>(kWorkW * kWorkH * 3), 0),
      m_backgroundRgb(static_cast<size_t>(kWorkW * kWorkH * 3), 0),
      m_weightMap(static_cast<size_t>(kWorkW * kWorkH), 0.0f) {}

void FallbackCvHandTracker::RequestBackgroundCalibration() noexcept {
    m_calibrateNext = true;
}

void FallbackCvHandTracker::ClearBackgroundCalibration() noexcept {
    m_hasBackground = false;
    m_calibrateNext = false;
}

float FallbackCvHandTracker::ComputeSkinScore(uint8_t r, uint8_t g, uint8_t b) noexcept {
    // BT.601 YCbCr conversion in [0, 255]
    const float rf = static_cast<float>(r);
    const float gf = static_cast<float>(g);
    const float bf = static_cast<float>(b);

    const float y  =  0.299f * rf + 0.587f * gf + 0.114f * bf;
    const float cb = 128.0f - 0.168736f * rf - 0.331264f * gf + 0.500000f * bf;
    const float cr = 128.0f + 0.500000f * rf - 0.418688f * gf - 0.081312f * bf;

    if (y < 42.0f || y > 248.0f) {
        return 0.0f;
    }

    // Classic Chai & Ngan YCbCr skin-tone cluster with soft Gaussian falloff
    // Center around Cb=102, Cr=153, tolerant across wide skin tones and warm lighting
    if (cb < 74.0f || cb > 130.0f || cr < 130.0f || cr > 178.0f) {
        return 0.0f;
    }

    // Reject pure gray/desaturated regions
    const uint8_t maxC = (std::max)({r, g, b});
    const uint8_t minC = (std::min)({r, g, b});
    if ((maxC - minC) < 14) {
        return 0.0f;
    }

    const float dCb = (cb - 102.0f) / 22.0f;
    const float dCr = (cr - 153.0f) / 18.0f;
    return std::exp(-0.5f * (dCb * dCb + dCr * dCr));
}

void FallbackCvHandTracker::DownsampleToRgb(
    const uint8_t* bgra,
    int width,
    int height,
    int strideBytes) {
    for (int y = 0; y < kWorkH; ++y) {
        const int sy = (y * height) / kWorkH;
        const uint8_t* srcRow = bgra + static_cast<size_t>(sy) * static_cast<size_t>(strideBytes);
        for (int x = 0; x < kWorkW; ++x) {
            const int sx = (x * width) / kWorkW;
            const uint8_t* px = srcRow + static_cast<size_t>(sx) * 4;
            const size_t dstIdx = (static_cast<size_t>(y) * kWorkW + static_cast<size_t>(x)) * 3;
            m_currRgb[dstIdx + 0] = px[2]; // R
            m_currRgb[dstIdx + 1] = px[1]; // G
            m_currRgb[dstIdx + 2] = px[0]; // B
        }
    }
}

FallbackCvHandTracker::ZoneResult FallbackCvHandTracker::DetectInZone(
    float minNormX,
    float maxNormX,
    float minNormY,
    float maxNormY,
    HandRole role) const {
    ZoneResult result;

    const int x0 = (std::max)(0, static_cast<int>(minNormX * kWorkW));
    const int x1 = (std::min)(kWorkW - 1, static_cast<int>(maxNormX * kWorkW));
    const int y0 = (std::max)(0, static_cast<int>(minNormY * kWorkH));
    const int y1 = (std::min)(kWorkH - 1, static_cast<int>(maxNormY * kWorkH));

    // Coarse 8x8 pixel block grid to find the highest-energy hand cluster and reject scattered noise
    constexpr int kCell = 8;
    constexpr int kGridW = kWorkW / kCell; // 20
    constexpr int kGridH = kWorkH / kCell; // 15
    std::array<float, kGridW * kGridH> cellEnergy{};

    const int gx0 = x0 / kCell;
    const int gx1 = x1 / kCell;
    const int gy0 = y0 / kCell;
    const int gy1 = y1 / kCell;

    for (int y = y0; y <= y1; ++y) {
        const int gy = y / kCell;
        for (int x = x0; x <= x1; ++x) {
            const float w = m_weightMap[static_cast<size_t>(y) * kWorkW + static_cast<size_t>(x)];
            if (w > 0.0f) {
                cellEnergy[static_cast<size_t>(gy) * kGridW + static_cast<size_t>(x / kCell)] += w;
            }
        }
    }

    // Find peak 3x3 cell neighborhood (24x24 working pixels ~ typical hand size)
    float bestNeighborhood = 0.0f;
    int bestGx = -1;
    int bestGy = -1;
    for (int gy = gy0; gy <= gy1; ++gy) {
        for (int gx = gx0; gx <= gx1; ++gx) {
            float sum = 0.0f;
            for (int dy = -1; dy <= 1; ++dy) {
                const int ny = gy + dy;
                if (ny < gy0 || ny > gy1) continue;
                for (int dx = -1; dx <= 1; ++dx) {
                    const int nx = gx + dx;
                    if (nx < gx0 || nx > gx1) continue;
                    sum += cellEnergy[static_cast<size_t>(ny) * kGridW + static_cast<size_t>(nx)];
                }
            }
            if (sum > bestNeighborhood) {
                bestNeighborhood = sum;
                bestGx = gx;
                bestGy = gy;
            }
        }
    }

    // Minimum energy threshold (~28 strong pixels inside the 24x24 cluster)
    constexpr float kMinClusterEnergy = 26.0f;
    if (bestGx < 0 || bestNeighborhood < kMinClusterEnergy) {
        return result;
    }

    // Compute refined weighted centroid & bounding box inside a window around the winning cluster
    const int winX0 = (std::max)(x0, (bestGx - 2) * kCell);
    const int winX1 = (std::min)(x1, (bestGx + 3) * kCell - 1);
    const int winY0 = (std::max)(y0, (bestGy - 2) * kCell);
    const int winY1 = (std::min)(y1, (bestGy + 3) * kCell - 1);

    double sumW = 0.0;
    double sumX = 0.0;
    double sumY = 0.0;
    int boxMinX = winX1;
    int boxMinY = winY1;
    int boxMaxX = winX0;
    int boxMaxY = winY0;

    for (int y = winY0; y <= winY1; ++y) {
        for (int x = winX0; x <= winX1; ++x) {
            const float w = m_weightMap[static_cast<size_t>(y) * kWorkW + static_cast<size_t>(x)];
            if (w > 0.25f) {
                sumW += static_cast<double>(w);
                sumX += static_cast<double>(x) * static_cast<double>(w);
                sumY += static_cast<double>(y) * static_cast<double>(w);
                if (x < boxMinX) boxMinX = x;
                if (y < boxMinY) boxMinY = y;
                if (x > boxMaxX) boxMaxX = x;
                if (y > boxMaxY) boxMaxY = y;
            }
        }
    }

    if (sumW < static_cast<double>(kMinClusterEnergy)) {
        return result;
    }

    const float cx = static_cast<float>(sumX / sumW) / static_cast<float>(kWorkW);
    const float cy = static_cast<float>(sumY / sumW) / static_cast<float>(kWorkH);

    result.detection.detected = true;
    result.detection.hasSkeleton = false;
    result.detection.controlPoint = {ClampF(cx, 0.0f, 1.0f), ClampF(cy, 0.0f, 1.0f)};
    result.detection.boundingBox = {
        static_cast<float>(boxMinX) / static_cast<float>(kWorkW),
        static_cast<float>(boxMinY) / static_cast<float>(kWorkH),
        static_cast<float>(boxMaxX + 1) / static_cast<float>(kWorkW),
        static_cast<float>(boxMaxY + 1) / static_cast<float>(kWorkH)
    };
    result.detection.confidence = ClampF(static_cast<float>(sumW / 180.0), 0.35f, 0.99f);
    result.detection.handednessScore = (role == HandRole::PitchRight) ? 0.9f : 0.1f;
    result.detection.role = role;
    return result;
}

TrackingFrameResult FallbackCvHandTracker::ProcessFrame(
    const uint8_t* mirroredBgra,
    int width,
    int height,
    int strideBytes) {
    const auto start = std::chrono::steady_clock::now();

    TrackingFrameResult out;
    out.activeBackend = TrackingBackend::BuiltInCV;

    if (mirroredBgra == nullptr || width <= 0 || height <= 0 || strideBytes < width * 4) {
        out.statusText = "Built-in CV: waiting for camera frame";
        return out;
    }

    DownsampleToRgb(mirroredBgra, width, height, strideBytes);

    if (m_calibrateNext) {
        m_backgroundRgb = m_currRgb;
        m_hasBackground = true;
        m_calibrateNext = false;
    }

    const size_t pixelCount = static_cast<size_t>(kWorkW * kWorkH);
    for (size_t i = 0; i < pixelCount; ++i) {
        const size_t idx = i * 3;
        const uint8_t r = m_currRgb[idx + 0];
        const uint8_t g = m_currRgb[idx + 1];
        const uint8_t b = m_currRgb[idx + 2];

        const float skin = ComputeSkinScore(r, g, b);

        float motion = 0.0f;
        if (m_hasPrevFrame) {
            const int diff = std::abs(static_cast<int>(r) - static_cast<int>(m_prevRgb[idx + 0])) +
                             std::abs(static_cast<int>(g) - static_cast<int>(m_prevRgb[idx + 1])) +
                             std::abs(static_cast<int>(b) - static_cast<int>(m_prevRgb[idx + 2]));
            motion = ClampF(static_cast<float>(diff - 22) / 90.0f, 0.0f, 1.0f);
        }

        if (m_hasBackground) {
            const int bgDiff = std::abs(static_cast<int>(r) - static_cast<int>(m_backgroundRgb[idx + 0])) +
                               std::abs(static_cast<int>(g) - static_cast<int>(m_backgroundRgb[idx + 1])) +
                               std::abs(static_cast<int>(b) - static_cast<int>(m_backgroundRgb[idx + 2]));
            const float fg = ClampF(static_cast<float>(bgDiff - 36) / 90.0f, 0.0f, 1.0f);
            // With calibrated background, foreground objects (any skin tone or sleeve) track cleanly
            m_weightMap[i] = fg * (0.65f + 0.55f * skin + 0.25f * motion);
        } else {
            // Without calibration, rely primarily on YCbCr skin likelihood boosted by motion
            float weight = (skin > 0.15f) ? (skin * (0.85f + 0.45f * motion)) : 0.0f;
            if (weight > 0.0f) {
                // Attenuate stationary skin in the upper-center face oval while keeping the
                // full playing field (including x in [0.42, 0.58] and moving hands) responsive.
                const float nx = static_cast<float>(i % static_cast<size_t>(kWorkW)) / static_cast<float>(kWorkW);
                const float ny = static_cast<float>(i / static_cast<size_t>(kWorkW)) / static_cast<float>(kWorkH);
                const float dx = (nx - 0.50f) / 0.10f;
                const float dy = (ny - 0.26f) / 0.16f;
                if (dx * dx + dy * dy < 1.0f) {
                    weight *= (0.12f + 0.88f * motion);
                }
            }
            m_weightMap[i] = weight;
        }
    }

    m_prevRgb = m_currRgb;
    m_hasPrevFrame = true;

    // Scan the full Left (Volume) and Right (Pitch) halves cleanly meeting at x = 0.50
    // so the entire pitch range [0.50, 0.93] and Single-Hand center sweeps stay active.
    auto leftZone = DetectInZone(0.02f, 0.499f, 0.08f, 0.94f, HandRole::VolumeLeft);
    auto rightZone = DetectInZone(0.50f, 0.98f, 0.08f, 0.94f, HandRole::PitchRight);

    out.volumeHand = leftZone.detection;
    out.pitchHand = rightZone.detection;
    out.statusText = m_hasBackground
        ? "Built-in CV (BG calibrated)"
        : "Built-in CV (skin + motion fallback)";

    const auto end = std::chrono::steady_clock::now();
    out.inferenceMs = std::chrono::duration<double, std::milli>(end - start).count();
    return out;
}

} // namespace theremin::core
