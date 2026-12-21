#include "linear_to_srgb_float_lookup.h"

#include <cmath>

namespace flexraw::core::develop::detail
{
namespace
{

// 목적: float bit pattern이 나타내는 linear-light 값의 sRGB 곡선 값을 double로 계산
// 입력: valueBits — 2^-9 이상 1 이하인 float의 bit pattern
// 출력: normalized sRGB 값
[[nodiscard]] double encodeReference(std::uint32_t valueBits)
{
    const double linearValue = std::bit_cast<float>(valueBits);
    return 1.055 * std::pow(linearValue, 1.0 / 2.4) - 0.055;
}

// 목적: 선형 보간에 필요한 모든 구간의 시작 값과 증가량 준비
// 입력: 없음
// 출력: float bit 순서로 정렬된 구간 table
[[nodiscard]] std::array<LinearToSrgbSegment, LinearToSrgbSegmentCount> buildSegments()
{
    std::array<LinearToSrgbSegment, LinearToSrgbSegmentCount> segments{};
    for (std::size_t index = 0; index < segments.size(); ++index)
    {
        const std::uint32_t bits =
            LinearToSrgbFirstBits + (static_cast<std::uint32_t>(index) << LinearToSrgbSegmentShift);
        const double begin = encodeReference(bits);
        const double end = encodeReference(bits + (1U << LinearToSrgbSegmentShift));
        segments[index] = {static_cast<float>(begin), static_cast<float>(end - begin)};
    }
    return segments;
}

}  // namespace

const std::array<LinearToSrgbSegment, LinearToSrgbSegmentCount> LinearToSrgbSegments = buildSegments();

}  // namespace flexraw::core::develop::detail
