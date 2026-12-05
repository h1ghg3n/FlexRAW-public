#pragma once

#include "geometry_processing.h"
#include "local_mask.h"

namespace flexraw::core::geometry
{

using LocalMaskGeometryResult = types::Result<types::LocalMaskGeometry, GeometryProcessingError>;

// 목적: source-fixed mask를 user rotation 뒤 canonical full frame으로 투영
// 입력: geometry: orientation 후 source 좌표, width/height: oriented extent, rotation: user 회전
// 출력: 같은 source 영역을 나타내는 canonical geometry 또는 validation/수치 오류
[[nodiscard]] LocalMaskGeometryResult projectLocalMaskGeometry(const types::LocalMaskGeometry& geometry,
                                                               std::uint32_t width,
                                                               std::uint32_t height,
                                                               types::RightAngleRotation rotation) noexcept;

// 목적: canonical mask 편집값을 source-fixed 저장 좌표로 역투영
// 입력: geometry: 회전 뒤 canonical 좌표, width/height: 회전 전 oriented extent, rotation: user 회전
// 출력: 저장 가능한 source-fixed geometry 또는 validation/수치 오류
[[nodiscard]] LocalMaskGeometryResult unprojectLocalMaskGeometry(const types::LocalMaskGeometry& geometry,
                                                                 std::uint32_t width,
                                                                 std::uint32_t height,
                                                                 types::RightAngleRotation rotation) noexcept;

}  // namespace flexraw::core::geometry
