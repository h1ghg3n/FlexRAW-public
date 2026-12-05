#include "develop_geometry_qt_adapter.h"

#include <algorithm>
#include <optional>
#include <utility>

#include "develop_processing.h"
#include "geometry_processing.h"
#include "geometry_qt_adapter.h"

namespace flexraw::core::geometry::qt_adapter
{
namespace
{

// 목적: geometry compatibility 실패를 기존 Develop invalid-argument 의미로 투영
// 입력: message: 실패한 geometry 단계 설명
// 출력: DevelopImageResult 실패 값
[[nodiscard]] develop::DevelopImageResult makeGeometryFailure(QString message)
{
    return develop::DevelopImageResult::failure({types::ErrorCode::InvalidArgument, std::move(message)});
}

}  // namespace

develop::DevelopImageResult applyDevelopGeometry(const QImage& sourceImage,
                                                 const types::DevelopParams& params,
                                                 const int grantedCpuPermits)
{
    if (sourceImage.isNull() || sourceImage.width() <= 0 || sourceImage.height() <= 0)
    {
        return makeGeometryFailure(QStringLiteral("Develop geometry source image is invalid."));
    }

    std::optional<QImage> rotated = applyRightAngleRotation(sourceImage, params.rightAngleRotation);
    if (!rotated.has_value())
    {
        return makeGeometryFailure(QStringLiteral("Develop right-angle rotation failed."));
    }
    QImage geometrySource = std::move(*rotated);

    const GeometryPlanResult plan = resolveGeometryPlan(static_cast<std::uint32_t>(geometrySource.width()),
                                                        static_cast<std::uint32_t>(geometrySource.height()),
                                                        params.crop,
                                                        develop::requiredDevelopInputHalo(params));
    if (plan.hasError())
    {
        return makeGeometryFailure(QStringLiteral("Develop crop geometry is invalid."));
    }

    QImage developSource = geometrySource;
    if (!isFullRegion(static_cast<std::uint32_t>(geometrySource.width()),
                      static_cast<std::uint32_t>(geometrySource.height()),
                      plan.value().developRegion))
    {
        std::optional<QImage> cropped = applyGeometry(geometrySource, plan.value().developRegion);
        if (!cropped.has_value())
        {
            return makeGeometryFailure(QStringLiteral("Develop crop source projection failed."));
        }
        developSource = std::move(*cropped);
    }

    develop::DevelopImageResult developed = develop::qt_adapter::apply(developSource, params, grantedCpuPermits);
    if (developed.hasError())
    {
        return developed;
    }
    if (isFullRegion(static_cast<std::uint32_t>(developed.value().width()),
                     static_cast<std::uint32_t>(developed.value().height()),
                     plan.value().outputRegion))
    {
        return developed;
    }

    std::optional<QImage> output = applyGeometry(developed.value(), plan.value().outputRegion);
    if (!output.has_value())
    {
        return makeGeometryFailure(QStringLiteral("Develop crop output projection failed."));
    }
    return develop::DevelopImageResult::success(std::move(*output));
}

namespace
{

// 목적: committed crop 기준 native region/halo 조립을 global과 masked 경로에서 공유
// 입력: full source, recipe, parent-local region, CPU grant와 optional borrowed adjustments
// 출력: region과 정확히 같은 크기의 Develop 결과 또는 기존 CoreError 의미
develop::DevelopImageResult applyRegionImpl(const QImage& sourceImage,
                                            const types::DevelopParams& params,
                                            const PixelRect& region,
                                            const int grantedCpuPermits,
                                            const std::span<const develop::LocalExposureAdjustment>* adjustments)
{
    if (sourceImage.isNull() || sourceImage.width() <= 0 || sourceImage.height() <= 0)
    {
        return makeGeometryFailure(QStringLiteral("Develop geometry source image is invalid."));
    }

    std::optional<QImage> rotated = applyRightAngleRotation(sourceImage, params.rightAngleRotation);
    if (!rotated.has_value())
    {
        return makeGeometryFailure(QStringLiteral("Develop right-angle rotation failed."));
    }
    QImage geometrySource = std::move(*rotated);

    const GeometryPlanResult cropPlan = resolveGeometryPlan(static_cast<std::uint32_t>(geometrySource.width()),
                                                            static_cast<std::uint32_t>(geometrySource.height()),
                                                            params.crop,
                                                            0);
    if (cropPlan.hasError() || region.width == 0 || region.height == 0 ||
        region.x > cropPlan.value().developRegion.width || region.y > cropPlan.value().developRegion.height ||
        region.width > cropPlan.value().developRegion.width - region.x ||
        region.height > cropPlan.value().developRegion.height - region.y)
    {
        return makeGeometryFailure(QStringLiteral("Develop detail region is invalid."));
    }

    const PixelRect absoluteOutput{
        cropPlan.value().developRegion.x + region.x,
        cropPlan.value().developRegion.y + region.y,
        region.width,
        region.height,
    };
    const std::uint32_t halo = develop::requiredDevelopInputHalo(params);
    const std::uint32_t developLeft = absoluteOutput.x > halo ? absoluteOutput.x - halo : 0U;
    const std::uint32_t developTop = absoluteOutput.y > halo ? absoluteOutput.y - halo : 0U;
    const std::uint32_t outputRight = absoluteOutput.x + absoluteOutput.width;
    const std::uint32_t outputBottom = absoluteOutput.y + absoluteOutput.height;
    const std::uint32_t developRight =
        outputRight + std::min(halo, static_cast<std::uint32_t>(geometrySource.width()) - outputRight);
    const std::uint32_t developBottom =
        outputBottom + std::min(halo, static_cast<std::uint32_t>(geometrySource.height()) - outputBottom);
    const PixelRect developRegion{developLeft, developTop, developRight - developLeft, developBottom - developTop};

    std::optional<QImage> cropped = applyGeometry(geometrySource, developRegion);
    if (!cropped.has_value())
    {
        return makeGeometryFailure(QStringLiteral("Develop detail source projection failed."));
    }
    const PixelRect outputRegion{
        absoluteOutput.x - developLeft, absoluteOutput.y - developTop, region.width, region.height};
    const develop::LocalExposureGridFieldView field{
        adjustments != nullptr ? *adjustments : std::span<const develop::LocalExposureAdjustment>{},
        {static_cast<std::uint32_t>(geometrySource.width()), static_cast<std::uint32_t>(geometrySource.height())},
        {absoluteOutput, {region.width, region.height}, outputRegion}};
    develop::DevelopImageResult developed = adjustments != nullptr
                                                ? develop::qt_adapter::apply(*cropped, params, field, grantedCpuPermits)
                                                : develop::qt_adapter::apply(*cropped, params, grantedCpuPermits);
    if (developed.hasError())
    {
        return developed;
    }

    std::optional<QImage> output = applyGeometry(developed.value(), outputRegion);
    if (!output.has_value())
    {
        return makeGeometryFailure(QStringLiteral("Develop detail output projection failed."));
    }
    return develop::DevelopImageResult::success(std::move(*output));
}

}  // namespace

// 목적: 기존 global native region 경로를 공통 geometry 조립에 전달
// 입력: full source, global params, crop-local region과 CPU grant
// 출력: 기존 global detail 결과
develop::DevelopImageResult applyDevelopGeometryRegion(const QImage& sourceImage,
                                                       const types::DevelopParams& params,
                                                       const PixelRect& region,
                                                       const int grantedCpuPermits)
{
    return applyRegionImpl(sourceImage, params, region, grantedCpuPermits, nullptr);
}

// 목적: canonical local field를 같은 native detail geometry에 전달
// 입력: full source, global params, region, borrowed adjustments와 CPU grant
// 출력: local exposure를 포함한 native detail
develop::DevelopImageResult applyDevelopGeometryRegion(const QImage& sourceImage,
                                                       const types::DevelopParams& params,
                                                       const PixelRect& region,
                                                       std::span<const develop::LocalExposureAdjustment> adjustments,
                                                       int grantedCpuPermits)
{
    return applyRegionImpl(sourceImage, params, region, grantedCpuPermits, &adjustments);
}

}  // namespace flexraw::core::geometry::qt_adapter
