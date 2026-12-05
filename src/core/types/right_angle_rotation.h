#pragma once

#include <cstdint>

#include "normalized_crop.h"

namespace flexraw::core::types
{

enum class RightAngleRotation : std::uint8_t
{
    None = 0,
    Clockwise90 = 1,
    Rotate180 = 2,
    CounterClockwise90 = 3,
};

// 목적: right-angle rotation 값이 지원하는 네 상태 중 하나인지 검사
// 입력: rotation: 검사할 persisted/product rotation 값
// 출력: None, Clockwise90, Rotate180, CounterClockwise90 중 하나이면 true
[[nodiscard]] constexpr bool isValidRightAngleRotation(const RightAngleRotation rotation) noexcept
{
    return rotation == RightAngleRotation::None || rotation == RightAngleRotation::Clockwise90 ||
           rotation == RightAngleRotation::Rotate180 || rotation == RightAngleRotation::CounterClockwise90;
}

// 목적: 현재 rotation에 추가 right-angle rotation을 clockwise quarter-turn 수로 합성
// 입력: current/delta: 각각 현재 상태와 추가로 적용할 유효한 rotation
// 출력: 두 rotation을 순서대로 적용한 canonical 상태
[[nodiscard]] constexpr RightAngleRotation composeRightAngleRotation(const RightAngleRotation current,
                                                                     const RightAngleRotation delta) noexcept
{
    const auto turns = (static_cast<std::uint8_t>(current) + static_cast<std::uint8_t>(delta)) % 4U;
    return static_cast<RightAngleRotation>(turns);
}

// 목적: rotation 적용 전 crop을 적용 후 canonical frame의 normalized rectangle로 변환
// 입력: crop: 현재 frame의 유효한 rectangle, delta: 추가로 적용할 right-angle rotation
// 출력: 동일한 source 영역을 포함하는 회전 후 normalized rectangle
[[nodiscard]] constexpr NormalizedCrop rotateNormalizedCrop(const NormalizedCrop& crop,
                                                            const RightAngleRotation delta) noexcept
{
    switch (delta)
    {
    case RightAngleRotation::None:
        return crop;
    case RightAngleRotation::Clockwise90:
        return {1.0 - crop.bottom, crop.left, 1.0 - crop.top, crop.right};
    case RightAngleRotation::Rotate180:
        return {1.0 - crop.right, 1.0 - crop.bottom, 1.0 - crop.left, 1.0 - crop.top};
    case RightAngleRotation::CounterClockwise90:
        return {crop.top, 1.0 - crop.right, crop.bottom, 1.0 - crop.left};
    }
    return crop;
}

}  // namespace flexraw::core::types
