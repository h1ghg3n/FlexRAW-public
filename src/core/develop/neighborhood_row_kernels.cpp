#include "neighborhood_row_kernels.h"

#include <algorithm>
#include <cmath>
#include <cstddef>

#include "linear_to_srgb_float_lookup.h"

namespace flexraw::core::develop::detail
{
namespace
{

constexpr float RedLuminanceWeight = 0.2126F;
constexpr float GreenLuminanceWeight = 0.7152F;
constexpr float BlueLuminanceWeight = 0.0722F;
constexpr float MinimumLuminanceForScaling = 0.00001F;
constexpr float InverseNine = 1.0F / 9.0F;
constexpr std::ptrdiff_t RgbaChannelCount = 4;

// 목적: linear RGB 값의 Rec.709 luminance 계산
// 입력: red/green/blue — linear-light channel 값
// 출력: linear-light luminance
[[nodiscard]] inline float luminance(float red, float green, float blue)
{
    return red * RedLuminanceWeight + green * GreenLuminanceWeight + blue * BlueLuminanceWeight;
}

// 목적: 값을 0~1로 제한
// 입력: value — 제한할 값
// 출력: 0~1 값
[[nodiscard]] inline float clampToUnit(float value)
{
    // 참조를 반환하는 std::clamp 대신 값만 고르는 식을 써서 compiler가 loop를 벡터화할 수 있게 한다.
    const float positive = value < 0.0F ? 0.0F : value;
    return positive > 1.0F ? 1.0F : positive;
}

// 목적: 두 값 중 큰 값 선택
// 입력: left/right — 비교할 값
// 출력: 큰 값
[[nodiscard]] inline float maximum(float left, float right)
{
    return left > right ? left : right;
}

// 목적: luminance가 거의 없는 pixel의 배율을 1로 되돌림
// 입력: luminance와 scale 줄, width
// 출력: 어두운 pixel만 1로 바뀐 scale 줄
void resetDarkPixelScale(const float* luminanceRow, float* scale, int width)
{
    // 나눗셈 loop 안에서 고르면 MSVC가 벡터화하지 못하므로 따로 처리한다.
    for (int column = 0; column < width; ++column)
    {
        if (luminanceRow[column] <= MinimumLuminanceForScaling)
        {
            scale[column] = 1.0F;
        }
    }
}

}  // namespace

void padRowEdges(float* row, int width, int radius)
{
    std::fill(row - radius, row, row[0]);
    std::fill(row + width, row + width + radius, row[width - 1]);
}

void calculateLuminanceRow(const ConstRgbRows& source, float* __restrict luminanceRow, int width)
{
    const float* __restrict red = source.red;
    const float* __restrict green = source.green;
    const float* __restrict blue = source.blue;
    for (int column = 0; column < width; ++column)
    {
        luminanceRow[column] = luminance(red[column], green[column], blue[column]);
    }
}

void encodeLinearRow(float* row, int width)
{
    for (int column = 0; column < width; ++column)
    {
        row[column] = encodeLinearToSrgb(row[column]);
    }
}

void sumThreeRows(const float* __restrict top,
                  const float* __restrict center,
                  const float* __restrict bottom,
                  float* __restrict sums,
                  int width)
{
    for (int column = -1; column <= width; ++column)
    {
        sums[column] = top[column] + center[column] + bottom[column];
    }
}

void calculateNoiseReductionScale(const ConstRgbRows& source,
                                  const ConstRgbRows& columnSums,
                                  float strength,
                                  float* __restrict localLuminance,
                                  float* __restrict sourceLuminance,
                                  float* __restrict scale,
                                  int width)
{
    const float* __restrict red = source.red;
    const float* __restrict green = source.green;
    const float* __restrict blue = source.blue;
    const float* __restrict redSums = columnSums.red;
    const float* __restrict greenSums = columnSums.green;
    const float* __restrict blueSums = columnSums.blue;
    for (int column = 0; column < width; ++column)
    {
        const float center = luminance(red[column], green[column], blue[column]);
        // 평균색의 luminance는 이웃 9개 luminance의 평균과 같다.
        const float average = luminance(redSums[column - 1] + redSums[column] + redSums[column + 1],
                                        greenSums[column - 1] + greenSums[column] + greenSums[column + 1],
                                        blueSums[column - 1] + blueSums[column] + blueSums[column + 1]) *
                              InverseNine;
        localLuminance[column] = average;
        sourceLuminance[column] = center;
        scale[column] = (center + (average - center) * strength) / maximum(center, MinimumLuminanceForScaling);
    }
    resetDarkPixelScale(sourceLuminance, scale, width);
}

void reduceNoiseInChannel(const float* __restrict source,
                          const float* __restrict columnSums,
                          const float* __restrict localLuminance,
                          const float* __restrict sourceLuminance,
                          const float* __restrict scale,
                          float colorStrength,
                          float* __restrict destination,
                          int width)
{
    for (int column = 0; column < width; ++column)
    {
        const float average = (columnSums[column - 1] + columnSums[column] + columnSums[column + 1]) * InverseNine;
        const float chromaDifference = average - localLuminance[column] - (source[column] - sourceLuminance[column]);
        destination[column] = clampToUnit(source[column] * scale[column] + chromaDifference * colorStrength);
    }
}

void calculateClarityScale(const float* __restrict luminanceRow,
                           const float* __restrict columnSums,
                           float clarity,
                           float* __restrict scale,
                           int width)
{
    for (int column = 0; column < width; ++column)
    {
        const float center = luminanceRow[column];
        const float average = (columnSums[column - 1] + columnSums[column] + columnSums[column + 1]) * InverseNine;
        const float midtoneWeight = 1.0F - std::fabs(center * 2.0F - 1.0F);
        scale[column] = clampToUnit(center + (center - average) * clarity * midtoneWeight) /
                        maximum(center, MinimumLuminanceForScaling);
    }
    resetDarkPixelScale(luminanceRow, scale, width);
}

void scaleRow(const float* __restrict source, const float* __restrict scale, float* __restrict destination, int width)
{
    for (int column = 0; column < width; ++column)
    {
        destination[column] = source[column] * scale[column];
    }
}

void accumulateEdgeDifference(const float* __restrict top,
                              const float* __restrict center,
                              const float* __restrict bottom,
                              float* __restrict maximumDifference,
                              int width)
{
    for (int column = 0; column < width; ++column)
    {
        const float horizontal =
            maximum(std::fabs(center[column] - center[column - 1]), std::fabs(center[column] - center[column + 1]));
        const float vertical =
            maximum(std::fabs(center[column] - top[column]), std::fabs(center[column] - bottom[column]));
        maximumDifference[column] = maximum(maximumDifference[column], maximum(horizontal, vertical));
    }
}

void calculateEdgeWeight(float* weights, float masking, int width)
{
    for (int column = 0; column < width; ++column)
    {
        weights[column] = 1.0F - masking * (1.0F - weights[column]);
    }
}

void sharpenRadiusOne(const float* __restrict top,
                      const float* __restrict center,
                      const float* __restrict bottom,
                      const float* __restrict weights,
                      float amount,
                      float* __restrict destination,
                      int width)
{
    for (int column = 0; column < width; ++column)
    {
        // 8-bit 입력은 x.5 경계값을 자주 만든다. 세로 합을 공유하거나 역수를 곱하면 경계에서 결과가 달라진다.
        const float sum = top[column - 1] + top[column] + top[column + 1] + center[column - 1] + center[column] +
                          center[column + 1] + bottom[column - 1] + bottom[column] + bottom[column + 1];
        const float signal = center[column] - sum / 9.0F;
        destination[column] = clampToUnit(center[column] + signal * amount * weights[column]) * 255.0F + 0.5F;
    }
}

void sharpenWideRadius(const float* __restrict source,
                       const float* __restrict broadColumnSums,
                       const float* __restrict fineColumnSums,
                       const float* __restrict weights,
                       const WideSharpeningOptions& options,
                       float* __restrict destination,
                       int width)
{
    const int radius = options.radius;
    const float amount = options.amount;
    const float detailWeight = options.detailWeight;
    const int diameter = radius * 2 + 1;
    const float inverseBroadCount = 1.0F / static_cast<float>(diameter * diameter);
    for (int column = 0; column < width; ++column)
    {
        float broadSum = 0.0F;
        for (int offset = -radius; offset <= radius; ++offset)
        {
            broadSum += broadColumnSums[column + offset];
        }
        const float fineSum = fineColumnSums[column - 1] + fineColumnSums[column] + fineColumnSums[column + 1];
        const float broadSignal = source[column] - broadSum * inverseBroadCount;
        const float fineSignal = source[column] - fineSum * InverseNine;
        const float signal = broadSignal + (fineSignal - broadSignal) * detailWeight;
        destination[column] = clampToUnit(source[column] + signal * amount * weights[column]) * 255.0F + 0.5F;
    }
}

void packRgba8Row(const ConstRgbRows& rounded,
                  const std::uint8_t* __restrict alphaSource,
                  std::uint8_t* __restrict destination,
                  int width)
{
    for (int column = 0; column < width; ++column)
    {
        const std::ptrdiff_t offset = column * RgbaChannelCount;
        destination[offset] = static_cast<std::uint8_t>(static_cast<int>(rounded.red[column]));
        destination[offset + 1] = static_cast<std::uint8_t>(static_cast<int>(rounded.green[column]));
        destination[offset + 2] = static_cast<std::uint8_t>(static_cast<int>(rounded.blue[column]));
        destination[offset + 3] = alphaSource[offset + 3];
    }
}

}  // namespace flexraw::core::develop::detail
