#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>

namespace flexraw::core::develop
{

struct Rgba8NeighborhoodView
{
    const unsigned char* sourcePixels{nullptr};
    std::ptrdiff_t sourceBytesPerLine{0};
    unsigned char* destinationPixels{nullptr};
    std::ptrdiff_t destinationBytesPerLine{0};
    int width{0};
    int height{0};
};

struct Float32NeighborhoodParameters
{
    float luminanceNoiseReduction{0.0F};
    float colorNoiseReduction{0.0F};
    float clarity{0.0F};
    float sharpeningAmount{0.0F};
    float sharpeningRadius{1.0F};
    float sharpeningDetail{0.0F};
    float sharpeningMasking{0.0F};
    int grantedCpuPermits{1};
};

// 목적: 지정 image 높이를 처리할 bounded Float32 stripe task 수 계산
// 입력: imageHeight — 처리할 전체 row 수
// 출력: 현재 internal stripe decomposition의 task 수
[[nodiscard]] int boundedFloat32NeighborhoodTaskCount(int imageHeight);

// source 한 줄의 point-local 결과를 빈틈 없는 RGBA8 줄에 쓴다. 여러 worker가 동시에 부르고 같은 줄을 다시 요청할 수
// 있다.
using Rgba8RowPreparer = std::function<bool(int row, std::uint8_t* destinationRow)>;

// 목적: point-local→NR→Clarity→Sharpening을 한 줄씩 이어 처리하고 stripe 단위로 worker에 배분
// 입력: view — 분리된 source/destination RGBA8 view, params — 보정 강도와 허가된 CPU permit 수,
//       prepareRow — NR/Clarity/Sharpening의 입력 줄을 만드는 함수
// 출력: 모든 줄을 쓰면 true, prepareRow가 실패하면 false; alpha는 source 값을 보존
[[nodiscard]] bool applyBoundedFloat32Neighborhood(const Rgba8NeighborhoodView& view,
                                                   const Float32NeighborhoodParameters& params,
                                                   const Rgba8RowPreparer& prepareRow);

}  // namespace flexraw::core::develop
