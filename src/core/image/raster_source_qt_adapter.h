#pragma once

#include <cstdint>

#include <QImage>
#include <QString>

#include "error.h"
#include "operation_types.h"
#include "pixel_geometry.h"
#include "result.h"

namespace flexraw::core::image::qt_adapter
{

struct OrientedRasterSource
{
    QImage image;
    types::PixelSize fullGeometry;
    std::uint8_t sourceOrientation{1};
};

using OrientedRasterSourceResult = types::Result<OrientedRasterSource, types::CoreError>;

// 목적: 같은 decoder observation으로 orientation 적용 full pixels와 geometry를 확정
// 입력: Preview/Export의 raster locator와 optional cooperative cancellation
// 출력: working sRGB pixels와 EXIF 1–8 provenance 또는 typed 오류
[[nodiscard]] OrientedRasterSourceResult decodeOrientedWorkingRaster(
    const QString& path, const types::CancellationToken* cancellationToken = nullptr);

}  // namespace flexraw::core::image::qt_adapter
