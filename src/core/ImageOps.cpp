#include "ImageOps.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace theremin::core {

namespace {

inline float Sigmoid(float x) noexcept {
    if (x >= 0.0f) {
        const float z = std::exp(-x);
        return 1.0f / (1.0f + z);
    }
    const float z = std::exp(x);
    return z / (1.0f + z);
}

inline float ComputeIoU(const RectF& a, const RectF& b) noexcept {
    const float ix1 = (a.x1 > b.x1) ? a.x1 : b.x1;
    const float iy1 = (a.y1 > b.y1) ? a.y1 : b.y1;
    const float ix2 = (a.x2 < b.x2) ? a.x2 : b.x2;
    const float iy2 = (a.y2 < b.y2) ? a.y2 : b.y2;
    const float iw = (ix2 > ix1) ? (ix2 - ix1) : 0.0f;
    const float ih = (iy2 > iy1) ? (iy2 - iy1) : 0.0f;
    const float inter = iw * ih;
    const float denom = a.Area() + b.Area() - inter;
    return (denom > 1e-6f) ? (inter / denom) : 0.0f;
}

inline void SampleBilinearRgbNormalized(
    const uint8_t* bgra,
    int width,
    int height,
    int strideBytes,
    float srcX,
    float srcY,
    float& outR,
    float& outG,
    float& outB) noexcept {
    if (srcX < 0.0f || srcY < 0.0f || srcX > static_cast<float>(width - 1) || srcY > static_cast<float>(height - 1)) {
        outR = 0.0f;
        outG = 0.0f;
        outB = 0.0f;
        return;
    }

    const int x0 = static_cast<int>(std::floor(srcX));
    const int y0 = static_cast<int>(std::floor(srcY));
    const int x1 = (x0 + 1 < width) ? (x0 + 1) : x0;
    const int y1 = (y0 + 1 < height) ? (y0 + 1) : y0;
    const float fx = srcX - static_cast<float>(x0);
    const float fy = srcY - static_cast<float>(y0);

    const uint8_t* row0 = bgra + static_cast<size_t>(y0) * static_cast<size_t>(strideBytes);
    const uint8_t* row1 = bgra + static_cast<size_t>(y1) * static_cast<size_t>(strideBytes);

    const uint8_t* p00 = row0 + static_cast<size_t>(x0) * 4;
    const uint8_t* p10 = row0 + static_cast<size_t>(x1) * 4;
    const uint8_t* p01 = row1 + static_cast<size_t>(x0) * 4;
    const uint8_t* p11 = row1 + static_cast<size_t>(x1) * 4;

    const float w00 = (1.0f - fx) * (1.0f - fy);
    const float w10 = fx * (1.0f - fy);
    const float w01 = (1.0f - fx) * fy;
    const float w11 = fx * fy;

    constexpr float kInv255 = 1.0f / 255.0f;
    // BGRA layout: [0]=B, [1]=G, [2]=R, [3]=A
    outB = (w00 * p00[0] + w10 * p10[0] + w01 * p01[0] + w11 * p11[0]) * kInv255;
    outG = (w00 * p00[1] + w10 * p10[1] + w01 * p01[1] + w11 * p11[1]) * kInv255;
    outR = (w00 * p00[2] + w10 * p10[2] + w01 * p01[2] + w11 * p11[2]) * kInv255;
}

} // namespace

void MirrorBgraHorizontal(
    const uint8_t* srcBgra,
    int srcStrideBytes,
    uint8_t* dstBgra,
    int dstStrideBytes,
    int width,
    int height) noexcept {
    if (srcBgra == nullptr || dstBgra == nullptr || width <= 0 || height <= 0) {
        return;
    }
    for (int y = 0; y < height; ++y) {
        const auto* srcRow = reinterpret_cast<const uint32_t*>(
            srcBgra + static_cast<size_t>(y) * static_cast<size_t>(srcStrideBytes));
        auto* dstRow = reinterpret_cast<uint32_t*>(
            dstBgra + static_cast<size_t>(y) * static_cast<size_t>(dstStrideBytes));
        for (int x = 0; x < width; ++x) {
            dstRow[x] = srcRow[width - 1 - x];
        }
    }
}

std::vector<Point2f> GenerateMediaPipePalmAnchors() {
    std::vector<Point2f> anchors;
    anchors.reserve(2016);

    constexpr std::array<std::pair<int, int>, 2> kLayers = {{{8, 2}, {16, 6}}};
    for (const auto& [stride, count] : kLayers) {
        const int grid = 192 / stride;
        for (int y = 0; y < grid; ++y) {
            for (int x = 0; x < grid; ++x) {
                const float ax = (static_cast<float>(x) + 0.5f) / static_cast<float>(grid);
                const float ay = (static_cast<float>(y) + 0.5f) / static_cast<float>(grid);
                for (int k = 0; k < count; ++k) {
                    anchors.push_back({ax, ay});
                }
            }
        }
    }
    return anchors;
}

LetterboxMeta PreprocessBgraToPalmTensor(
    const uint8_t* bgra,
    int width,
    int height,
    int strideBytes,
    int targetSize,
    TensorLayout layout,
    std::vector<float>& outTensor) {
    LetterboxMeta meta;
    meta.srcWidth = width;
    meta.srcHeight = height;
    meta.dstWidth = targetSize;
    meta.dstHeight = targetSize;

    constexpr int kMaxTensorDim = 4096;
    if (bgra == nullptr || width <= 0 || height <= 0 || targetSize <= 0 ||
        targetSize > kMaxTensorDim || strideBytes < width * 4) {
        outTensor.clear();
        return meta;
    }

    const size_t totalFloats = static_cast<size_t>(targetSize) * static_cast<size_t>(targetSize) * 3;
    outTensor.assign(totalFloats, 0.0f);

    const float ratioX = static_cast<float>(targetSize) / static_cast<float>(width);
    const float ratioY = static_cast<float>(targetSize) / static_cast<float>(height);
    const float ratio = (ratioX < ratioY) ? ratioX : ratioY;
    const int scaledW = (std::max)(1, static_cast<int>(static_cast<float>(width) * ratio));
    const int scaledH = (std::max)(1, static_cast<int>(static_cast<float>(height) * ratio));

    const int padLeft = (targetSize - scaledW) / 2;
    const int padTop = (targetSize - scaledH) / 2;

    meta.ratio = ratio;
    meta.padLeftOrig = static_cast<float>(padLeft) / ratio;
    meta.padTopOrig = static_cast<float>(padTop) / ratio;
    meta.scale = static_cast<float>((width > height) ? width : height);

    const float invScaleX = (scaledW > 1) ? static_cast<float>(width - 1) / static_cast<float>(scaledW - 1) : 0.0f;
    const float invScaleY = (scaledH > 1) ? static_cast<float>(height - 1) / static_cast<float>(scaledH - 1) : 0.0f;
    const size_t planeSize = static_cast<size_t>(targetSize) * static_cast<size_t>(targetSize);

    for (int dy = 0; dy < scaledH; ++dy) {
        const float srcY = static_cast<float>(dy) * invScaleY;
        const int dstY = dy + padTop;
        for (int dx = 0; dx < scaledW; ++dx) {
            const float srcX = static_cast<float>(dx) * invScaleX;
            const int dstX = dx + padLeft;

            float r = 0.0f, g = 0.0f, b = 0.0f;
            SampleBilinearRgbNormalized(bgra, width, height, strideBytes, srcX, srcY, r, g, b);

            const size_t pixelIdx = static_cast<size_t>(dstY) * static_cast<size_t>(targetSize) + static_cast<size_t>(dstX);
            if (layout == TensorLayout::NHWC) {
                outTensor[pixelIdx * 3 + 0] = r;
                outTensor[pixelIdx * 3 + 1] = g;
                outTensor[pixelIdx * 3 + 2] = b;
            } else {
                outTensor[0 * planeSize + pixelIdx] = r;
                outTensor[1 * planeSize + pixelIdx] = g;
                outTensor[2 * planeSize + pixelIdx] = b;
            }
        }
    }

    return meta;
}

std::vector<PalmDetection> DecodeMediaPipePalms(
    const float* regressors,
    const float* rawScores,
    const std::vector<Point2f>& anchors,
    const LetterboxMeta& meta,
    float scoreThreshold,
    float nmsThreshold,
    int maxPalms) {
    std::vector<PalmDetection> candidates;
    if (regressors == nullptr || rawScores == nullptr || anchors.empty() ||
        meta.dstWidth <= 0 || meta.dstHeight <= 0 ||
        !std::isfinite(meta.scale) || !std::isfinite(meta.padLeftOrig) || !std::isfinite(meta.padTopOrig)) {
        return candidates;
    }

    const float invInputW = 1.0f / static_cast<float>(meta.dstWidth);
    const float invInputH = 1.0f / static_cast<float>(meta.dstHeight);

    for (size_t i = 0; i < anchors.size(); ++i) {
        if (!std::isfinite(rawScores[i])) {
            continue;
        }
        const float score = Sigmoid(rawScores[i]);
        if (!std::isfinite(score) || score < scoreThreshold) {
            continue;
        }

        const float* reg = regressors + i * 18;
        bool finiteReg = true;
        for (int r = 0; r < 18; ++r) {
            if (!std::isfinite(reg[r])) {
                finiteReg = false;
                break;
            }
        }
        if (!finiteReg) {
            continue;
        }

        const float cx = reg[0] * invInputW + anchors[i].x;
        const float cy = reg[1] * invInputH + anchors[i].y;
        const float bw = reg[2] * invInputW;
        const float bh = reg[3] * invInputH;

        PalmDetection det;
        det.score = score;
        det.bbox.x1 = (cx - bw * 0.5f) * meta.scale - meta.padLeftOrig;
        det.bbox.y1 = (cy - bh * 0.5f) * meta.scale - meta.padTopOrig;
        det.bbox.x2 = (cx + bw * 0.5f) * meta.scale - meta.padLeftOrig;
        det.bbox.y2 = (cy + bh * 0.5f) * meta.scale - meta.padTopOrig;

        for (int k = 0; k < 7; ++k) {
            const float lx = (reg[4 + 2 * k] * invInputW + anchors[i].x) * meta.scale - meta.padLeftOrig;
            const float ly = (reg[5 + 2 * k] * invInputH + anchors[i].y) * meta.scale - meta.padTopOrig;
            det.keypoints[static_cast<size_t>(k)] = {lx, ly};
        }
        candidates.push_back(det);
    }

    std::sort(candidates.begin(), candidates.end(), [](const PalmDetection& a, const PalmDetection& b) {
        return a.score > b.score;
    });

    std::vector<PalmDetection> kept;
    kept.reserve(static_cast<size_t>((std::max)(1, maxPalms)));
    for (const auto& cand : candidates) {
        bool suppressed = false;
        for (const auto& existing : kept) {
            if (ComputeIoU(cand.bbox, existing.bbox) > nmsThreshold) {
                suppressed = true;
                break;
            }
        }
        if (!suppressed) {
            kept.push_back(cand);
            if (static_cast<int>(kept.size()) >= maxPalms) {
                break;
            }
        }
    }
    return kept;
}

HandCropTransform ComputeHandCropFromPalm(const PalmDetection& palm, int inputSize) noexcept {
    HandCropTransform t;
    t.inputSize = inputSize;

    // MediaPipe hand orientation: vector from wrist (keypoint 0) to middle finger MCP (keypoint 2)
    const Point2f& p1 = palm.keypoints[0];
    const Point2f& p2 = palm.keypoints[2];

    double radians = (kPi * 0.5) - std::atan2(static_cast<double>(-(p2.y - p1.y)), static_cast<double>(p2.x - p1.x));
    radians = radians - kTwoPi * std::floor((radians + kPi) / kTwoPi);

    t.pivotX = 0.5f * (palm.bbox.x1 + palm.bbox.x2);
    t.pivotY = 0.5f * (palm.bbox.y1 + palm.bbox.y2);
    t.cosA = static_cast<float>(std::cos(radians));
    t.sinA = static_cast<float>(std::sin(radians));

    // Rotate the 7 palm keypoints into upright frame and compute their axis-aligned bounding box
    float minX = 1e9f, minY = 1e9f, maxX = -1e9f, maxY = -1e9f;
    for (const auto& kp : palm.keypoints) {
        const float dx = kp.x - t.pivotX;
        const float dy = kp.y - t.pivotY;
        const float rx = t.cosA * dx + t.sinA * dy + t.pivotX;
        const float ry = -t.sinA * dx + t.cosA * dy + t.pivotY;
        if (rx < minX) minX = rx;
        if (ry < minY) minY = ry;
        if (rx > maxX) maxX = rx;
        if (ry > maxY) maxY = ry;
    }

    const float boxW = (std::max)(1.0f, maxX - minX);
    const float boxH = (std::max)(1.0f, maxY - minY);

    // Match OpenCV Zoo mp_handpose.py constants:
    // PALM_BOX_SHIFT_VECTOR = [0, -0.4], PALM_BOX_ENLARGE_FACTOR = 3.0
    const float shiftY = -0.4f * boxH;
    t.rotCenterX = 0.5f * (minX + maxX);
    t.rotCenterY = 0.5f * (minY + maxY) + shiftY;
    const float enlargedW = boxW * 3.0f;
    const float enlargedH = boxH * 3.0f;
    t.sideLen = (std::max)(8.0f, (enlargedW > enlargedH) ? enlargedW : enlargedH);
    return t;
}

Point2f InverseProjectHandPoint(const HandCropTransform& t, float u, float v) noexcept {
    if (t.inputSize <= 0 || !std::isfinite(u) || !std::isfinite(v) || !std::isfinite(t.sideLen)) {
        return {0.0f, 0.0f};
    }
    const float halfIn = static_cast<float>(t.inputSize) * 0.5f;
    const float scale = t.sideLen / static_cast<float>(t.inputSize);
    const float rx = t.rotCenterX + (u - halfIn) * scale;
    const float ry = t.rotCenterY + (v - halfIn) * scale;

    const float drx = rx - t.pivotX;
    const float dry = ry - t.pivotY;
    const float origX = t.pivotX + t.cosA * drx - t.sinA * dry;
    const float origY = t.pivotY + t.sinA * drx + t.cosA * dry;
    return {origX, origY};
}

void WarpHandCropToTensor(
    const uint8_t* bgra,
    int width,
    int height,
    int strideBytes,
    const HandCropTransform& transform,
    TensorLayout layout,
    std::vector<float>& outTensor) {
    constexpr int kMaxTensorDim = 4096;
    const int n = transform.inputSize;
    if (bgra == nullptr || width <= 0 || height <= 0 || n <= 0 ||
        n > kMaxTensorDim || strideBytes < width * 4) {
        outTensor.clear();
        return;
    }

    const size_t planeSize = static_cast<size_t>(n) * static_cast<size_t>(n);
    outTensor.assign(planeSize * 3, 0.0f);

    for (int v = 0; v < n; ++v) {
        const float vf = static_cast<float>(v) + 0.5f;
        for (int u = 0; u < n; ++u) {
            const float uf = static_cast<float>(u) + 0.5f;
            const Point2f srcPt = InverseProjectHandPoint(transform, uf, vf);

            float r = 0.0f, g = 0.0f, b = 0.0f;
            SampleBilinearRgbNormalized(bgra, width, height, strideBytes, srcPt.x, srcPt.y, r, g, b);

            const size_t idx = static_cast<size_t>(v) * static_cast<size_t>(n) + static_cast<size_t>(u);
            if (layout == TensorLayout::NHWC) {
                outTensor[idx * 3 + 0] = r;
                outTensor[idx * 3 + 1] = g;
                outTensor[idx * 3 + 2] = b;
            } else {
                outTensor[0 * planeSize + idx] = r;
                outTensor[1 * planeSize + idx] = g;
                outTensor[2 * planeSize + idx] = b;
            }
        }
    }
}

HandDetection DecodeMediaPipeHandLandmarks(
    const float* landmarks63,
    float presenceScore,
    float handednessScore,
    const HandCropTransform& transform,
    int imageWidth,
    int imageHeight) noexcept {
    HandDetection hand;
    if (landmarks63 == nullptr || imageWidth <= 0 || imageHeight <= 0 ||
        transform.inputSize <= 0 || !std::isfinite(transform.sideLen) ||
        !std::isfinite(presenceScore)) {
        return hand;
    }

    const float invW = 1.0f / static_cast<float>(imageWidth);
    const float invH = 1.0f / static_cast<float>(imageHeight);
    const float depthScale = (transform.sideLen / static_cast<float>(transform.inputSize)) * invW;

    float minX = 1.0f, minY = 1.0f, maxX = 0.0f, maxY = 0.0f;
    for (int i = 0; i < 21; ++i) {
        const float u = landmarks63[i * 3 + 0];
        const float v = landmarks63[i * 3 + 1];
        const float z = landmarks63[i * 3 + 2];
        if (!std::isfinite(u) || !std::isfinite(v) || !std::isfinite(z)) {
            return HandDetection{};
        }
        const Point2f orig = InverseProjectHandPoint(transform, u, v);
        if (!std::isfinite(orig.x) || !std::isfinite(orig.y)) {
            return HandDetection{};
        }

        const float nx = ClampF(orig.x * invW, 0.0f, 1.0f);
        const float ny = ClampF(orig.y * invH, 0.0f, 1.0f);
        hand.landmarks[static_cast<size_t>(i)] = {nx, ny, z * depthScale};

        if (nx < minX) minX = nx;
        if (ny < minY) minY = ny;
        if (nx > maxX) maxX = nx;
        if (ny > maxY) maxY = ny;
    }

    hand.detected = true;
    hand.hasSkeleton = true;
    hand.confidence = ClampF(presenceScore, 0.0f, 1.0f);
    hand.handednessScore = ClampF(std::isfinite(handednessScore) ? handednessScore : 0.5f, 0.0f, 1.0f);
    hand.boundingBox = {minX, minY, maxX, maxY};
    hand.controlPoint = HandThereminMapper::ComputeControlPointFromLandmarks(hand.landmarks);
    return hand;
}

void AssignHandsToThereminSlots(
    const std::vector<HandDetection>& hands,
    HandDetection& outVolumeHand,
    HandDetection& outPitchHand) noexcept {
    outVolumeHand = {};
    outPitchHand = {};
    if (hands.empty()) {
        return;
    }

    if (hands.size() == 1) {
        const auto& h = hands[0];
        if (h.controlPoint.x < 0.5f) {
            outVolumeHand = h;
            outVolumeHand.role = HandRole::VolumeLeft;
        } else {
            outPitchHand = h;
            outPitchHand.role = HandRole::PitchRight;
        }
        return;
    }

    // With 2+ hands, pick the two highest-confidence hands and assign leftmost -> Volume, rightmost -> Pitch.
    std::vector<HandDetection> sorted = hands;
    std::sort(sorted.begin(), sorted.end(), [](const HandDetection& a, const HandDetection& b) {
        return a.confidence > b.confidence;
    });
    const HandDetection& first = sorted[0];
    const HandDetection& second = sorted[1];

    if (first.controlPoint.x <= second.controlPoint.x) {
        outVolumeHand = first;
        outPitchHand = second;
    } else {
        outVolumeHand = second;
        outPitchHand = first;
    }
    outVolumeHand.role = HandRole::VolumeLeft;
    outPitchHand.role = HandRole::PitchRight;
}

} // namespace theremin::core
