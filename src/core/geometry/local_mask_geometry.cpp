#include "local_mask_geometry.h"

#include <cmath>
#include <utility>

namespace flexraw::core::geometry
{
namespace
{

// 목적: normalized edge point를 right-angle rotation으로 투영
// 입력: point: finite source point, rotation: 검증된 회전
// 출력: canonical normalized point; 화면 밖 anchor도 보존
[[nodiscard]] types::LocalMaskPoint rotatePoint(const types::LocalMaskPoint point,
                                                const types::RightAngleRotation rotation) noexcept
{
    switch (rotation)
    {
    case types::RightAngleRotation::Clockwise90:
        return {1.0 - point.y, point.x};
    case types::RightAngleRotation::Rotate180:
        return {1.0 - point.x, 1.0 - point.y};
    case types::RightAngleRotation::CounterClockwise90:
        return {point.y, 1.0 - point.x};
    case types::RightAngleRotation::None:
        return point;
    }
    return point;
}

}  // namespace

LocalMaskGeometryResult projectLocalMaskGeometry(const types::LocalMaskGeometry& geometry,
                                                 const std::uint32_t width,
                                                 const std::uint32_t height,
                                                 const types::RightAngleRotation rotation) noexcept
{
    const auto size = resolveRightAngleOutputSize(width, height, rotation);
    if (size.hasError())
    {
        return LocalMaskGeometryResult::failure(size.error());
    }
    if (!types::isValidLocalMaskGeometry(geometry))
    {
        return LocalMaskGeometryResult::failure({GeometryProcessingErrorCode::InvalidRegion});
    }
    if (rotation == types::RightAngleRotation::None)
    {
        return LocalMaskGeometryResult::success(geometry);
    }
    types::LocalMaskGeometry result;
    if (const auto* linear = std::get_if<types::LinearGradientMask>(&geometry))
    {
        result = types::LinearGradientMask{
            rotatePoint(linear->start, rotation), rotatePoint(linear->end, rotation), linear->inverted};
    }
    else
    {
        auto radial = std::get<types::RadialGradientMask>(geometry);
        radial.center = rotatePoint(radial.center, rotation);
        radial.radiusX = radial.radiusX * width / size.value().width;
        radial.radiusY = radial.radiusY * height / size.value().height;
        double cosine = std::cos(radial.rotationRadians);
        double sine = std::sin(radial.rotationRadians);
        if (rotation == types::RightAngleRotation::Clockwise90)
        {
            const double previousCosine = cosine;
            cosine = -sine;
            sine = previousCosine;
        }
        else if (rotation == types::RightAngleRotation::CounterClockwise90)
        {
            const double previousCosine = cosine;
            cosine = sine;
            sine = -previousCosine;
        }
        else
        {
            cosine = -cosine;
            sine = -sine;
        }
        radial.rotationRadians = std::atan2(sine, cosine);
        result = radial;
    }
    if (!types::isValidLocalMaskGeometry(result))
    {
        return LocalMaskGeometryResult::failure({GeometryProcessingErrorCode::InvalidRegion});
    }
    return LocalMaskGeometryResult::success(std::move(result));
}

LocalMaskGeometryResult unprojectLocalMaskGeometry(const types::LocalMaskGeometry& geometry,
                                                   const std::uint32_t width,
                                                   const std::uint32_t height,
                                                   const types::RightAngleRotation rotation) noexcept
{
    const auto size = resolveRightAngleOutputSize(width, height, rotation);
    if (size.hasError())
    {
        return LocalMaskGeometryResult::failure(size.error());
    }
    auto inverse = rotation;
    if (rotation == types::RightAngleRotation::Clockwise90)
    {
        inverse = types::RightAngleRotation::CounterClockwise90;
    }
    else if (rotation == types::RightAngleRotation::CounterClockwise90)
    {
        inverse = types::RightAngleRotation::Clockwise90;
    }
    return projectLocalMaskGeometry(geometry, size.value().width, size.value().height, inverse);
}

}  // namespace flexraw::core::geometry
