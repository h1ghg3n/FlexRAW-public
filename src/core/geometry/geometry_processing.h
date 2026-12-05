#pragma once

#include <cstdint>
#include <variant>

#include "normalized_crop.h"
#include "pixel_geometry.h"
#include "result.h"
#include "rgba8_image_view.h"
#include "right_angle_rotation.h"

namespace flexraw::core::geometry
{

using PixelRect = types::PixelRect;
using PixelSize = types::PixelSize;

struct GeometryPlan
{
    PixelRect developRegion;
    PixelRect outputRegion;

    [[nodiscard]] bool operator==(const GeometryPlan& other) const = default;
};

enum class GeometryProcessingErrorCode : std::uint8_t
{
    InvalidCrop,
    InvalidRotation,
    UnsupportedGeometry,
    InvalidRegion,
    GeometryMismatch,
    AliasedStorage,
};

struct GeometryProcessingError
{
    GeometryProcessingErrorCode code{GeometryProcessingErrorCode::InvalidCrop};

    [[nodiscard]] bool operator==(const GeometryProcessingError& other) const = default;
};

using GeometryPlanResult = types::Result<GeometryPlan, GeometryProcessingError>;
using GeometrySizeResult = types::Result<PixelSize, GeometryProcessingError>;
using GeometryProcessingResult = types::Result<std::monostate, GeometryProcessingError>;

// 목적: right-angle rotation 뒤의 canonical output geometry 계산
// 입력: sourceWidth/sourceHeight: source orientation 적용 후 extent, rotation: user rotation
// 출력: 유효한 회전 뒤 width/height 또는 neutral geometry 오류
[[nodiscard]] GeometrySizeResult resolveRightAngleOutputSize(std::uint32_t sourceWidth,
                                                             std::uint32_t sourceHeight,
                                                             types::RightAngleRotation rotation) noexcept;

// 목적: pixel region이 지정 source geometry 전체를 나타내는지 확인
// 입력: sourceWidth/sourceHeight: source extent, region: source 좌표계 rectangle
// 출력: origin과 extent가 source 전체와 같으면 true
[[nodiscard]] bool isFullRegion(std::uint32_t sourceWidth,
                                std::uint32_t sourceHeight,
                                const PixelRect& region) noexcept;

// 목적: normalized crop과 Develop halo를 canonical pixel geometry로 단 한 번 해석
// 입력: sourceWidth/sourceHeight: orientation 적용 후 geometry, crop: normalized edge, developHalo: 필요한 주변 pixel
// 출력: Develop 입력 region과 그 결과 안의 최종 crop region 또는 neutral geometry 오류
[[nodiscard]] GeometryPlanResult resolveGeometryPlan(std::uint32_t sourceWidth,
                                                     std::uint32_t sourceHeight,
                                                     const types::NormalizedCrop& crop,
                                                     std::uint32_t developHalo) noexcept;

// 목적: source의 지정 pixel region을 별도 RGBA8 destination에 복사
// 입력: source/destination: non-overlapping validated view, sourceRegion: 복사할 source pixel rectangle
// 출력: destination 갱신 성공 또는 neutral geometry 오류, 메모리 allocation은 수행하지 않음
[[nodiscard]] GeometryProcessingResult applyGeometry(image::ConstRgba8ImageView source,
                                                     image::MutableRgba8ImageView destination,
                                                     const PixelRect& sourceRegion) noexcept;

// 목적: source orientation 적용 후 RGBA8 image를 right-angle rotation으로 별도 destination에 투영
// 입력: source/destination: non-overlapping validated view, rotation: 적용할 user rotation
// 출력: destination 갱신 성공 또는 rotation/geometry 오류, 메모리 allocation은 수행하지 않음
[[nodiscard]] GeometryProcessingResult applyRightAngleRotation(image::ConstRgba8ImageView source,
                                                               image::MutableRgba8ImageView destination,
                                                               types::RightAngleRotation rotation) noexcept;

}  // namespace flexraw::core::geometry
