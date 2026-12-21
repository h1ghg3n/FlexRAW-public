#pragma once

#include <cstdint>

namespace flexraw::core::develop::detail
{

// 모든 함수는 channel별로 분리된 한 줄을 처리한다. 이웃 pixel을 읽는 입력은 호출 전에 padRowEdges로 좌우를 채워야 한다.

struct ConstRgbRows
{
    const float* red{nullptr};
    const float* green{nullptr};
    const float* blue{nullptr};
};

// 목적: image 좌우 끝 값을 바깥쪽으로 복제해 이웃 조회의 경계 검사를 제거
// 입력: row — 앞뒤로 radius 이상 여유가 있는 줄, width와 radius
// 출력: [-radius, width + radius) 범위가 채워진 줄
void padRowEdges(float* row, int width, int radius);

// 목적: linear RGB 한 줄의 Rec.709 luminance 계산
// 입력: source — linear RGB 줄과 width
// 출력: luminance 줄
void calculateLuminanceRow(const ConstRgbRows& source, float* luminanceRow, int width);

// 목적: linear-light 한 줄을 normalized sRGB로 제자리 변환
// 입력: row — linear-light 줄과 width
// 출력: 0~1 normalized sRGB 줄
void encodeLinearRow(float* row, int width);

// 목적: 세로 3개 sample의 합을 구해 이웃 pixel이 공유하는 값 준비
// 입력: 좌우가 1 pixel 이상 채워진 위/현재/아래 줄과 width
// 출력: [-1, width + 1) 범위의 세로 합
void sumThreeRows(const float* top, const float* center, const float* bottom, float* sums, int width);

// 목적: NR의 3x3 평균 luminance와 pixel별 luminance 배율 계산
// 입력: source — linear RGB 줄, columnSums — channel별 세로 합, strength와 width
// 출력: 평균 luminance, source luminance와 배율 줄
void calculateNoiseReductionScale(const ConstRgbRows& source,
                                  const ConstRgbRows& columnSums,
                                  float strength,
                                  float* localLuminance,
                                  float* sourceLuminance,
                                  float* scale,
                                  int width);

// 목적: 한 channel에 luminance/color NR 적용
// 입력: source와 세로 합, calculateNoiseReductionScale의 세 결과, color 강도와 width
// 출력: 0~1 linear-light channel 줄
void reduceNoiseInChannel(const float* source,
                          const float* columnSums,
                          const float* localLuminance,
                          const float* sourceLuminance,
                          const float* scale,
                          float colorStrength,
                          float* destination,
                          int width);

// 목적: Clarity가 RGB에 공통으로 곱할 pixel별 luminance 배율 계산
// 입력: luminance 줄과 그 세로 합, clarity 강도와 width
// 출력: 배율 줄
void calculateClarityScale(const float* luminanceRow, const float* columnSums, float clarity, float* scale, int width);

// 목적: 한 channel에 pixel별 배율 적용
// 입력: source와 scale 줄, width
// 출력: 배율을 곱한 줄
void scaleRow(const float* source, const float* scale, float* destination, int width);

// 목적: 상하좌우 이웃과의 최대 차이를 channel마다 누적
// 입력: 좌우가 1 pixel 이상 채워진 위/현재/아래 줄, 지금까지의 최댓값과 width
// 출력: 이 channel까지 반영한 최댓값 줄
void accumulateEdgeDifference(
    const float* top, const float* center, const float* bottom, float* maximumDifference, int width);

// 목적: 최대 이웃 차이를 Sharpening edge weight로 변환
// 입력: weights — accumulateEdgeDifference 결과, masking과 width
// 출력: 0~1 edge weight 줄
void calculateEdgeWeight(float* weights, float masking, int width);

// 목적: radius 1 Sharpening 결과를 정수 변환 직전 값으로 계산
// 입력: 좌우가 1 pixel 이상 채워진 위/현재/아래 encoded 줄, edge weight, amount와 width
// 출력: 0~255 범위에 반올림용 0.5를 더한 channel 줄
void sharpenRadiusOne(const float* top,
                      const float* center,
                      const float* bottom,
                      const float* weights,
                      float amount,
                      float* destination,
                      int width);

struct WideSharpeningOptions
{
    int radius{2};
    float amount{0.0F};
    float detailWeight{0.5F};
};

// 목적: radius 2 이상의 넓은 신호와 3x3 세부 신호를 섞은 Sharpening 계산
// 입력: encoded source, radius 전체와 3줄의 세로 합, edge weight, options와 width
// 출력: 0~255 범위에 반올림용 0.5를 더한 channel 줄
void sharpenWideRadius(const float* source,
                       const float* broadColumnSums,
                       const float* fineColumnSums,
                       const float* weights,
                       const WideSharpeningOptions& options,
                       float* destination,
                       int width);

// 목적: Sharpening이 계산한 RGB 줄을 source alpha와 함께 RGBA8로 저장
// 입력: rounded — 0 이상 256 미만 값, alphaSource — RGBA8 줄과 width
// 출력: RGBA8 destination 줄
void packRgba8Row(const ConstRgbRows& rounded, const std::uint8_t* alphaSource, std::uint8_t* destination, int width);

}  // namespace flexraw::core::develop::detail
