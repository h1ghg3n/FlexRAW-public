#include "geometry_qt_adapter.h"

#include <limits>
#include <utility>

#include <QRect>
#include <QTransform>

namespace flexraw::core::geometry::qt_adapter
{

std::optional<QImage> applyGeometry(const QImage& sourceImage, const PixelRect& sourceRegion)
{
    if (sourceImage.isNull() || sourceImage.width() <= 0 || sourceImage.height() <= 0 || sourceRegion.width == 0 ||
        sourceRegion.height == 0 || sourceRegion.x > static_cast<std::uint32_t>(sourceImage.width()) ||
        sourceRegion.y > static_cast<std::uint32_t>(sourceImage.height()) ||
        sourceRegion.width > static_cast<std::uint32_t>(sourceImage.width()) - sourceRegion.x ||
        sourceRegion.height > static_cast<std::uint32_t>(sourceImage.height()) - sourceRegion.y ||
        sourceRegion.x > static_cast<std::uint32_t>(std::numeric_limits<int>::max()) ||
        sourceRegion.y > static_cast<std::uint32_t>(std::numeric_limits<int>::max()) ||
        sourceRegion.width > static_cast<std::uint32_t>(std::numeric_limits<int>::max()) ||
        sourceRegion.height > static_cast<std::uint32_t>(std::numeric_limits<int>::max()))
    {
        return std::nullopt;
    }

    QImage output = sourceImage.copy(QRect(static_cast<int>(sourceRegion.x),
                                           static_cast<int>(sourceRegion.y),
                                           static_cast<int>(sourceRegion.width),
                                           static_cast<int>(sourceRegion.height)));
    return output.isNull() ? std::nullopt : std::optional<QImage>{std::move(output)};
}

std::optional<QImage> applyRightAngleRotation(const QImage& sourceImage, const types::RightAngleRotation rotation)
{
    if (sourceImage.isNull() || !types::isValidRightAngleRotation(rotation))
    {
        return std::nullopt;
    }
    if (rotation == types::RightAngleRotation::None)
    {
        return sourceImage;
    }

    qreal degrees = 0.0;
    switch (rotation)
    {
    case types::RightAngleRotation::None:
        break;
    case types::RightAngleRotation::Clockwise90:
        degrees = 90.0;
        break;
    case types::RightAngleRotation::Rotate180:
        degrees = 180.0;
        break;
    case types::RightAngleRotation::CounterClockwise90:
        degrees = -90.0;
        break;
    }
    QImage output = sourceImage.transformed(QTransform().rotate(degrees));
    return output.isNull() ? std::nullopt : std::optional<QImage>{std::move(output)};
}

}  // namespace flexraw::core::geometry::qt_adapter
