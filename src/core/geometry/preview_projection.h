#pragma once

#include "geometry_processing.h"

namespace flexraw::core::geometry
{

// Preview 전용 concrete plan입니다. canonicalRegion은 최종 출력이며 inputSize에는 같은 grid의 halo가 포함됩니다.
// Source proxy는 orientation/user rotation 뒤 fullGeometry의 outer edges 전체를 나타내야 합니다.
struct PreviewProjectionPlan
{
    PixelSize fullGeometry;
    PixelSize proxyGeometry;
    PixelRect canonicalRegion;
    PixelSize outputSize;
    PixelSize inputSize;
    PixelRect outputInInput;
    std::uint32_t halo{0};

    bool operator==(const PreviewProjectionPlan&) const = default;
};

using PreviewProjectionPlanResult = types::Result<PreviewProjectionPlan, GeometryProcessingError>;

// 목적: full canonical crop을 한 번 정수화하고 proxy density와 동일 위상의 halo grid 결정
// 입력: full/proxy geometry, normalized crop와 기존 Develop의 raster halo
// 출력: allocation 없는 concrete Preview plan 또는 neutral geometry 오류
[[nodiscard]] PreviewProjectionPlanResult resolvePreviewProjectionPlan(PixelSize fullGeometry,
                                                                       PixelSize proxyGeometry,
                                                                       const types::NormalizedCrop& crop,
                                                                       std::uint32_t halo) noexcept;

// 목적: full proxy 이웃에서 pixel-center bilinear sampling으로 exact region과 halo 투영
// 입력: non-alias straight RGBA8 view와 검증할 plan; source/destination은 호출 동안만 borrow
// 출력: logical destination pixel 갱신 또는 오류; source와 row padding은 유지
[[nodiscard]] GeometryProcessingResult applyPreviewProjection(image::ConstRgba8ImageView source,
                                                              image::MutableRgba8ImageView destination,
                                                              const PreviewProjectionPlan& plan) noexcept;

}  // namespace flexraw::core::geometry
