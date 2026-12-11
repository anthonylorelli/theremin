#pragma once

#include "HandTrackingTypes.h"

#include <array>
#include <cstdint>
#include <vector>

namespace theremin::core {

enum class TensorLayout : int32_t {
    NHWC = 0, // [1, H, W, 3] (default for OpenCV Zoo MediaPipe ONNX models)
    NCHW = 1  // [1, 3, H, W]
};

struct LetterboxMeta {
    int srcWidth = 0;
    int srcHeight = 0;
    int dstWidth = 192;
    int dstHeight = 192;
    float ratio = 1.0f;
    float padLeftOrig = 0.0f;
    float padTopOrig = 0.0f;
    float scale = 1.0f;
};

struct PalmDetection {
    RectF bbox{};                    // Pixel coordinates in original mirrored image
    std::array<Point2f, 7> keypoints{}; // 7 MediaPipe palm landmarks in pixel coordinates
    float score = 0.0f;
};

/// Describes the rotated square ROI crop used to feed MediaPipe Hand Landmark (224x224)
/// and map its 21 landmarks back to original image pixels.
struct HandCropTransform {
    float pivotX = 0.0f;
    float pivotY = 0.0f;
    float cosA = 1.0f;
    float sinA = 0.0f;
    float rotCenterX = 0.0f;
    float rotCenterY = 0.0f;
    float sideLen = 224.0f;
    int inputSize = 224;
};

/// Copies a BGRA8 image horizontally mirrored (selfie view) into `dstBgra`.
void MirrorBgraHorizontal(
    const uint8_t* srcBgra,
    int srcStrideBytes,
    uint8_t* dstBgra,
    int dstStrideBytes,
    int width,
    int height) noexcept;

/// Generates the 2,016 SSD anchors matching OpenCV Zoo's `palm_detection_mediapipe_2023feb.onnx`
/// (24x24 grid x 2 anchors + 12x12 grid x 6 anchors).
std::vector<Point2f> GenerateMediaPipePalmAnchors();

/// Letterboxes a BGRA8 image into a square RGB float32 tensor in [0, 1] for MediaPipe Palm Detection.
LetterboxMeta PreprocessBgraToPalmTensor(
    const uint8_t* bgra,
    int width,
    int height,
    int strideBytes,
    int targetSize,
    TensorLayout layout,
    std::vector<float>& outTensor);

/// Decodes MediaPipe Palm Detection SSD outputs (`regressors` [2016 x 18], `scores` [2016])
/// with sigmoid activation and greedy IoU Non-Maximum Suppression.
std::vector<PalmDetection> DecodeMediaPipePalms(
    const float* regressors,
    const float* rawScores,
    const std::vector<Point2f>& anchors,
    const LetterboxMeta& meta,
    float scoreThreshold = 0.55f,
    float nmsThreshold = 0.30f,
    int maxPalms = 2);

/// Computes the exact upright rotated square crop transform for a detected palm,
/// matching OpenCV Zoo `mp_handpose.py` orientation & shift/enlarge constants.
HandCropTransform ComputeHandCropFromPalm(const PalmDetection& palm, int inputSize = 224) noexcept;

/// Warps and crops a BGRA8 image directly into a 224x224 RGB float32 [0, 1] tensor via bilinear sampling.
void WarpHandCropToTensor(
    const uint8_t* bgra,
    int width,
    int height,
    int strideBytes,
    const HandCropTransform& transform,
    TensorLayout layout,
    std::vector<float>& outTensor);

/// Projects a single point `(u, v)` from hand-model input space `[0, inputSize]` back to original pixel space.
Point2f InverseProjectHandPoint(const HandCropTransform& transform, float u, float v) noexcept;

/// Decodes 21 MediaPipe hand landmarks (63 floats: x, y, z) into a normalized `HandDetection`.
HandDetection DecodeMediaPipeHandLandmarks(
    const float* landmarks63,
    float presenceScore,
    float handednessScore,
    const HandCropTransform& transform,
    int imageWidth,
    int imageHeight) noexcept;

/// Assigns up to 2 hand detections to Volume (Left zone) and Pitch (Right zone) slots.
void AssignHandsToThereminSlots(
    const std::vector<HandDetection>& hands,
    HandDetection& outVolumeHand,
    HandDetection& outPitchHand) noexcept;

} // namespace theremin::core
