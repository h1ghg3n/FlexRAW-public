#pragma once

#include <cmath>

namespace flexraw::core::types
{

struct NormalizedCrop
{
    double left{0.0};
    double top{0.0};
    double right{1.0};
    double bottom{1.0};

    [[nodiscard]] bool operator==(const NormalizedCrop& other) const = default;
};

// 목적: normalized crop edge가 canonical image 범위 안의 non-empty rectangle인지 검사
// 입력: crop: source orientation 적용 후 좌표계의 normalized edge
// 출력: 모든 값이 finite이고 0 <= left < right <= 1, 0 <= top < bottom <= 1이면 true
[[nodiscard]] inline bool isValidNormalizedCrop(const NormalizedCrop& crop) noexcept
{
    return std::isfinite(crop.left) && std::isfinite(crop.top) && std::isfinite(crop.right) &&
           std::isfinite(crop.bottom) && crop.left >= 0.0 && crop.top >= 0.0 && crop.left < crop.right &&
           crop.top < crop.bottom && crop.right <= 1.0 && crop.bottom <= 1.0;
}

// 목적: crop이 전체 canonical image를 나타내는 기본값인지 확인
// 입력: crop: 검사할 normalized edge
// 출력: 네 edge가 full-frame 기본값과 정확히 같으면 true
[[nodiscard]] inline bool isFullNormalizedCrop(const NormalizedCrop& crop) noexcept
{
    return crop == NormalizedCrop{};
}

}  // namespace flexraw::core::types
