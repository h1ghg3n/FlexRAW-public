#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>

namespace flexraw::core::develop::detail
{

struct LinearToSrgbSegment
{
    float value{0.0F};
    float delta{0.0F};
};

// Float exponent와 mantissa 상위 bit를 index로 사용해 sRGB 곡선이 시작하는 2^-9부터 1까지 덮는다.
constexpr int LinearToSrgbSegmentBits = 10;
constexpr int LinearToSrgbOctaveCount = 9;
constexpr int LinearToSrgbSegmentShift = 23 - LinearToSrgbSegmentBits;
constexpr std::uint32_t LinearToSrgbFirstBits = static_cast<std::uint32_t>(127 - LinearToSrgbOctaveCount) << 23;
constexpr std::size_t LinearToSrgbSegmentCount = std::size_t{LinearToSrgbOctaveCount} << LinearToSrgbSegmentBits;
constexpr float LinearToSrgbLinearEnd = 0.0031308F;

extern const std::array<LinearToSrgbSegment, LinearToSrgbSegmentCount> LinearToSrgbSegments;

// 목적: linear-light 값을 양자화 없이 normalized sRGB Float32로 변환
// 입력: linearValue — 변환할 linear-light 값
// 출력: 0~1로 clamp하고 std::pow 식과 1e-6 이내로 일치하는 값, NaN은 NaN으로 유지
[[nodiscard]] inline float encodeLinearToSrgb(float linearValue)
{
    if (!(linearValue > LinearToSrgbLinearEnd))
    {
        return std::max(linearValue * 12.92F, 0.0F);
    }
    if (linearValue >= 1.0F)
    {
        return 1.0F;
    }

    constexpr std::uint32_t FractionMask = (1U << LinearToSrgbSegmentShift) - 1U;
    constexpr float FractionScale = 1.0F / static_cast<float>(1U << LinearToSrgbSegmentShift);
    const std::uint32_t offset = std::bit_cast<std::uint32_t>(linearValue) - LinearToSrgbFirstBits;
    const LinearToSrgbSegment& segment = LinearToSrgbSegments[offset >> LinearToSrgbSegmentShift];
    return segment.value + segment.delta * (static_cast<float>(offset & FractionMask) * FractionScale);
}

}  // namespace flexraw::core::develop::detail
