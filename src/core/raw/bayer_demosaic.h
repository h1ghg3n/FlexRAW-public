#pragma once

#include <array>
#include <cstdint>
#include <optional>

namespace flexraw::core::raw
{

enum class BayerChannel : std::uint8_t
{
    Red = 0,
    Green = 1,
    Blue = 2,
};

// 2x2 반복 단위에서 [row % 2][column % 2] 위치의 color
struct BayerPattern
{
    std::array<std::array<BayerChannel, 2>, 2> channels{};
};

// Mirror padding이 color 배치를 유지하려면 양쪽 축이 이 길이 이상이어야 한다.
inline constexpr int MinimumBayerDemosaicDimension = 20;

// 목적: dcraw filter mask가 표준 2x2 RGB Bayer 배치인지 판정
// 입력: filters: 8x2 위치별 2-bit color mask, colorCount: sensor color 수
// 출력: 표준 배치, 4색 sensor나 다른 반복 배치면 nullopt
[[nodiscard]] std::optional<BayerPattern> bayerPatternFromFilters(std::uint32_t filters, int colorCount) noexcept;

// 목적: pixel마다 한 color만 있는 linear RGB image의 나머지 두 color를 방향별 색 차이로 복원
// 입력: image: row-major pixel별 [R, G, B, 미사용], width/height: MinimumBayerDemosaicDimension 이상의 pixel 크기,
//       pattern: 기록된 color 위치
// 출력: image의 R, G, B 갱신; sensor가 기록한 값은 그대로 유지하고 memory 부족이면 std::bad_alloc 전달
void demosaicBayer(std::uint16_t (*image)[4], int width, int height, const BayerPattern& pattern);

}  // namespace flexraw::core::raw
