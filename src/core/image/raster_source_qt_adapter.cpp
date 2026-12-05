#include "raster_source_qt_adapter.h"

#include <utility>

#include <QColorSpace>
#include <QImageIOHandler>
#include <QImageReader>

namespace flexraw::core::image::qt_adapter
{

// 목적: Preview/Export가 같은 orientation과 working color 의미로 raster를 읽음
// 입력: decoder가 실제로 열 source path와 optional cancellation
// 출력: 변환된 full image/proof 또는 지원하지 않는 orientation/decode 오류
OrientedRasterSourceResult decodeOrientedWorkingRaster(const QString& path,
                                                       const types::CancellationToken* cancellationToken)
{
    if (cancellationToken && cancellationToken->isCancellationRequested())
    {
        return OrientedRasterSourceResult::failure(
            {types::ErrorCode::Cancelled, QStringLiteral("Raster decode was cancelled.")});
    }
    QImageReader reader(path);
    const QSize encoded = reader.size();
    std::uint8_t orientation = 0;
    switch (reader.transformation())
    {
    case QImageIOHandler::TransformationNone:
        orientation = 1;
        break;
    case QImageIOHandler::TransformationMirror:
        orientation = 2;
        break;
    case QImageIOHandler::TransformationRotate180:
        orientation = 3;
        break;
    case QImageIOHandler::TransformationFlip:
        orientation = 4;
        break;
    case QImageIOHandler::TransformationFlipAndRotate90:
        orientation = 5;
        break;
    case QImageIOHandler::TransformationRotate90:
        orientation = 6;
        break;
    case QImageIOHandler::TransformationMirrorAndRotate90:
        orientation = 7;
        break;
    case QImageIOHandler::TransformationRotate270:
        orientation = 8;
        break;
    default:
        return OrientedRasterSourceResult::failure(
            {types::ErrorCode::UnsupportedFormat, QStringLiteral("Raster orientation is unsupported.")});
    }
    reader.setAutoTransform(true);
    QImage decoded = reader.read();
    const QSize full = orientation >= 5 ? encoded.transposed() : encoded;
    if (!encoded.isValid() || decoded.isNull() || decoded.size() != full)
    {
        return OrientedRasterSourceResult::failure(
            {types::ErrorCode::DecodeFailed, QStringLiteral("Raster full geometry differs from decoded pixels.")});
    }
    if (cancellationToken && cancellationToken->isCancellationRequested())
    {
        return OrientedRasterSourceResult::failure(
            {types::ErrorCode::Cancelled, QStringLiteral("Raster decode was cancelled.")});
    }
    if (decoded.colorSpace().isValid())
    {
        decoded = decoded.convertedToColorSpace(QColorSpace(QColorSpace::SRgb));
    }
    else
    {
        decoded.setColorSpace(QColorSpace(QColorSpace::SRgb));
    }
    if (decoded.isNull())
    {
        return OrientedRasterSourceResult::failure(
            {types::ErrorCode::DecodeFailed, QStringLiteral("Raster working sRGB conversion failed.")});
    }
    if (cancellationToken && cancellationToken->isCancellationRequested())
    {
        return OrientedRasterSourceResult::failure(
            {types::ErrorCode::Cancelled, QStringLiteral("Raster color conversion was cancelled.")});
    }
    return OrientedRasterSourceResult::success(
        {std::move(decoded),
         {static_cast<std::uint32_t>(full.width()), static_cast<std::uint32_t>(full.height())},
         orientation});
}

}  // namespace flexraw::core::image::qt_adapter
