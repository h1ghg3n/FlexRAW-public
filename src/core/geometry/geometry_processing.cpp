#include "geometry_processing.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace flexraw::core::geometry
{
namespace
{

constexpr std::size_t Rgba8BytesPerPixel = 4U;

// 목적: 두 validated image storage 범위가 겹치는지 정수 address 범위로 검사
// 입력: source/destination: 비교할 byte span
// 출력: 하나 이상의 byte가 겹치면 true
[[nodiscard]] bool storageRangesOverlap(std::span<const std::uint8_t> source,
                                        std::span<std::uint8_t> destination) noexcept
{
    const std::uintptr_t sourceBegin = reinterpret_cast<std::uintptr_t>(source.data());
    const std::uintptr_t destinationBegin = reinterpret_cast<std::uintptr_t>(destination.data());
    if (sourceBegin > std::numeric_limits<std::uintptr_t>::max() - source.size() ||
        destinationBegin > std::numeric_limits<std::uintptr_t>::max() - destination.size())
    {
        return true;
    }
    return sourceBegin < destinationBegin + destination.size() && destinationBegin < sourceBegin + source.size();
}

// 목적: geometry processing error Result 생성
// 입력: code: 실패 원인
// 출력: 지정 오류를 담은 GeometryProcessingResult
[[nodiscard]] GeometryProcessingResult makeFailure(const GeometryProcessingErrorCode code) noexcept
{
    return GeometryProcessingResult::failure({code});
}

}  // namespace

GeometrySizeResult resolveRightAngleOutputSize(const std::uint32_t sourceWidth,
                                               const std::uint32_t sourceHeight,
                                               const types::RightAngleRotation rotation) noexcept
{
    if (!types::isValidRightAngleRotation(rotation))
    {
        return GeometrySizeResult::failure({GeometryProcessingErrorCode::InvalidRotation});
    }
    if (sourceWidth == 0 || sourceHeight == 0)
    {
        return GeometrySizeResult::failure({GeometryProcessingErrorCode::UnsupportedGeometry});
    }
    if (rotation == types::RightAngleRotation::Clockwise90 || rotation == types::RightAngleRotation::CounterClockwise90)
    {
        return GeometrySizeResult::success({sourceHeight, sourceWidth});
    }
    return GeometrySizeResult::success({sourceWidth, sourceHeight});
}

bool isFullRegion(const std::uint32_t sourceWidth, const std::uint32_t sourceHeight, const PixelRect& region) noexcept
{
    return region.x == 0 && region.y == 0 && region.width == sourceWidth && region.height == sourceHeight;
}

GeometryPlanResult resolveGeometryPlan(const std::uint32_t sourceWidth,
                                       const std::uint32_t sourceHeight,
                                       const types::NormalizedCrop& crop,
                                       const std::uint32_t developHalo) noexcept
{
    if (!types::isValidNormalizedCrop(crop))
    {
        return GeometryPlanResult::failure({GeometryProcessingErrorCode::InvalidCrop});
    }
    if (sourceWidth == 0 || sourceHeight == 0)
    {
        return GeometryPlanResult::failure({GeometryProcessingErrorCode::UnsupportedGeometry});
    }

    const auto floorEdge = [](const double edge, const std::uint32_t extent) {
        return static_cast<std::uint32_t>(std::floor(edge * extent));
    };
    const auto ceilEdge = [](const double edge, const std::uint32_t extent) {
        return static_cast<std::uint32_t>(std::ceil(edge * extent));
    };

    const std::uint32_t cropLeft = std::min(floorEdge(crop.left, sourceWidth), sourceWidth - 1U);
    const std::uint32_t cropTop = std::min(floorEdge(crop.top, sourceHeight), sourceHeight - 1U);
    const std::uint32_t cropRight = std::clamp(ceilEdge(crop.right, sourceWidth), cropLeft + 1U, sourceWidth);
    const std::uint32_t cropBottom = std::clamp(ceilEdge(crop.bottom, sourceHeight), cropTop + 1U, sourceHeight);

    const std::uint32_t developLeft = cropLeft > developHalo ? cropLeft - developHalo : 0U;
    const std::uint32_t developTop = cropTop > developHalo ? cropTop - developHalo : 0U;
    const std::uint32_t rightRoom = sourceWidth - cropRight;
    const std::uint32_t bottomRoom = sourceHeight - cropBottom;
    const std::uint32_t developRight = cropRight + std::min(developHalo, rightRoom);
    const std::uint32_t developBottom = cropBottom + std::min(developHalo, bottomRoom);

    return GeometryPlanResult::success({
        .developRegion = {developLeft, developTop, developRight - developLeft, developBottom - developTop},
        .outputRegion = {cropLeft - developLeft, cropTop - developTop, cropRight - cropLeft, cropBottom - cropTop},
    });
}

GeometryProcessingResult applyGeometry(const image::ConstRgba8ImageView source,
                                       const image::MutableRgba8ImageView destination,
                                       const PixelRect& sourceRegion) noexcept
{
    if (sourceRegion.width == 0 || sourceRegion.height == 0 || sourceRegion.x > source.width() ||
        sourceRegion.y > source.height() || sourceRegion.width > source.width() - sourceRegion.x ||
        sourceRegion.height > source.height() - sourceRegion.y)
    {
        return makeFailure(GeometryProcessingErrorCode::InvalidRegion);
    }
    if (destination.width() != sourceRegion.width || destination.height() != sourceRegion.height)
    {
        return makeFailure(GeometryProcessingErrorCode::GeometryMismatch);
    }
    if (storageRangesOverlap(source.bytes(), destination.bytes()))
    {
        return makeFailure(GeometryProcessingErrorCode::AliasedStorage);
    }

    const std::size_t rowBytes = static_cast<std::size_t>(sourceRegion.width) * Rgba8BytesPerPixel;
    const std::size_t sourceOffset = static_cast<std::size_t>(sourceRegion.x) * Rgba8BytesPerPixel;
    for (std::uint32_t row = 0; row < sourceRegion.height; ++row)
    {
        const std::span<const std::uint8_t> sourceRow = source.rowBytes(sourceRegion.y + row);
        const std::span<std::uint8_t> destinationRow = destination.rowBytes(row);
        std::memcpy(destinationRow.data(), sourceRow.data() + sourceOffset, rowBytes);
    }
    return GeometryProcessingResult::success({});
}

GeometryProcessingResult applyRightAngleRotation(const image::ConstRgba8ImageView source,
                                                 const image::MutableRgba8ImageView destination,
                                                 const types::RightAngleRotation rotation) noexcept
{
    const GeometrySizeResult outputSize = resolveRightAngleOutputSize(source.width(), source.height(), rotation);
    if (outputSize.hasError())
    {
        return GeometryProcessingResult::failure(outputSize.error());
    }
    if (destination.width() != outputSize.value().width || destination.height() != outputSize.value().height)
    {
        return makeFailure(GeometryProcessingErrorCode::GeometryMismatch);
    }
    if (storageRangesOverlap(source.bytes(), destination.bytes()))
    {
        return makeFailure(GeometryProcessingErrorCode::AliasedStorage);
    }

    for (std::uint32_t destinationRow = 0; destinationRow < destination.height(); ++destinationRow)
    {
        std::span<std::uint8_t> destinationBytes = destination.rowBytes(destinationRow);
        for (std::uint32_t destinationColumn = 0; destinationColumn < destination.width(); ++destinationColumn)
        {
            std::uint32_t sourceColumn = destinationColumn;
            std::uint32_t sourceRow = destinationRow;
            switch (rotation)
            {
            case types::RightAngleRotation::None:
                break;
            case types::RightAngleRotation::Clockwise90:
                sourceColumn = destinationRow;
                sourceRow = source.height() - 1U - destinationColumn;
                break;
            case types::RightAngleRotation::Rotate180:
                sourceColumn = source.width() - 1U - destinationColumn;
                sourceRow = source.height() - 1U - destinationRow;
                break;
            case types::RightAngleRotation::CounterClockwise90:
                sourceColumn = source.width() - 1U - destinationRow;
                sourceRow = destinationColumn;
                break;
            }

            const std::span<const std::uint8_t> sourceBytes = source.rowBytes(sourceRow);
            std::memcpy(destinationBytes.data() + static_cast<std::size_t>(destinationColumn) * Rgba8BytesPerPixel,
                        sourceBytes.data() + static_cast<std::size_t>(sourceColumn) * Rgba8BytesPerPixel,
                        Rgba8BytesPerPixel);
        }
    }
    return GeometryProcessingResult::success({});
}

}  // namespace flexraw::core::geometry
