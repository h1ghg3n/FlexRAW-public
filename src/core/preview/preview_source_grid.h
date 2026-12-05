#pragma once

#include <cstdint>

#include "pixel_geometry.h"

namespace flexraw::core::preview
{

// Source binding 증명이 아닌 sampling provenance입니다. Proxy outer edges는 oriented full frame 전체를 나타냅니다.
// sourceOrientation은 원본 observation의 EXIF 방향이며 이미 적용한 pending transform을 재적용하지 않습니다.
struct PreviewSourceGrid
{
    types::PixelSize orientedFullGeometry;
    types::PixelSize proxyGeometry;
    std::uint8_t sourceOrientation{1};
    bool orientationApplied{false};

    bool operator==(const PreviewSourceGrid&) const = default;
};

// 목적: full-frame proxy의 positive extent와 알려진 적용 완료 orientation 검사
// 입력: source grid와 실제 raster extent
// 출력: 추정 없이 같은 outer-edge mapping을 사용할 수 있으면 true
[[nodiscard]] constexpr bool isValidPreviewSourceGrid(const PreviewSourceGrid& grid, types::PixelSize raster) noexcept
{
    return grid.orientationApplied && grid.orientedFullGeometry.width > 0 && grid.orientedFullGeometry.height > 0 &&
           raster.width > 0 && raster.height > 0 && grid.proxyGeometry == raster &&
           raster.width <= grid.orientedFullGeometry.width && raster.height <= grid.orientedFullGeometry.height &&
           grid.sourceOrientation >= 1 && grid.sourceOrientation <= 8;
}

}  // namespace flexraw::core::preview
