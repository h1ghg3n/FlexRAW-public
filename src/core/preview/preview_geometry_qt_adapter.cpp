#include "preview_geometry_qt_adapter.h"

#include <limits>
#include <span>
#include <utility>

#include <QColorSpace>

#include "develop_geometry_qt_adapter.h"
#include "develop_processing.h"
#include "geometry_qt_adapter.h"

namespace flexraw::core::preview
{
namespace
{

// 목적: Preview projection 실패를 기존 geometry error 의미로 반환
// 입력: 진단용 technical message
// 출력: InvalidArgument result
ProjectedPreviewResult failure(const char* message)
{
    return ProjectedPreviewResult::failure({types::ErrorCode::InvalidArgument, QString::fromLatin1(message)});
}

// 목적: plan의 input extent가 Qt image로 표현 가능한지 검사
// 입력: neutral extent
// 출력: positive signed int 범위이면 true
bool qtSize(types::PixelSize size)
{
    return size.width > 0 && size.height > 0 &&
           size.width <= static_cast<std::uint32_t>(std::numeric_limits<int>::max()) &&
           size.height <= static_cast<std::uint32_t>(std::numeric_limits<int>::max());
}

// 목적: normalized crop을 다시 해석하지 않고 exact Preview grid를 현상
// 입력: full-frame proxy/grid, recipe와 caller CPU grant
// 출력: 기존 Develop 순서의 crop 결과와 actual sampling plan
ProjectedPreviewResult applyProjection(const QImage& source,
                                       const PreviewSourceGrid& grid,
                                       const types::DevelopParams& params,
                                       int grantedCpuPermits,
                                       const std::span<const develop::LocalExposureAdjustment>* adjustments)
{
    if (source.isNull() ||
        !isValidPreviewSourceGrid(
            grid, {static_cast<std::uint32_t>(source.width()), static_cast<std::uint32_t>(source.height())}))
    {
        return failure("Preview source grid is invalid.");
    }
    const auto full = geometry::resolveRightAngleOutputSize(
        grid.orientedFullGeometry.width, grid.orientedFullGeometry.height, params.rightAngleRotation);
    const auto proxy = geometry::resolveRightAngleOutputSize(
        grid.proxyGeometry.width, grid.proxyGeometry.height, params.rightAngleRotation);
    if (full.hasError() || proxy.hasError())
    {
        return failure("Preview rotation is invalid.");
    }
    const auto plan = geometry::resolvePreviewProjectionPlan(
        full.value(), proxy.value(), params.crop, develop::requiredDevelopInputHalo(params));
    if (plan.hasError() || !qtSize(plan.value().inputSize))
    {
        return failure("Preview projection geometry is invalid.");
    }
    const bool fullRegion =
        geometry::isFullRegion(full.value().width, full.value().height, plan.value().canonicalRegion);
    if (adjustments == nullptr && fullRegion)
    {
        auto developed = geometry::qt_adapter::applyDevelopGeometry(source, params, grantedCpuPermits);
        if (developed.hasError())
        {
            return ProjectedPreviewResult::failure(developed.error());
        }
        return ProjectedPreviewResult::success({std::move(developed.value()), plan.value()});
    }
    const auto rotated = geometry::qt_adapter::applyRightAngleRotation(source, params.rightAngleRotation);
    if (!rotated)
    {
        return failure("Preview source rotation failed.");
    }
    const QImage normalized =
        rotated->format() == QImage::Format_RGBA8888 ? *rotated : rotated->convertToFormat(QImage::Format_RGBA8888);
    QImage projected = fullRegion ? normalized
                                  : QImage(static_cast<int>(plan.value().inputSize.width),
                                           static_cast<int>(plan.value().inputSize.height),
                                           QImage::Format_RGBA8888);
    projected.setColorSpace(source.colorSpace());
    if (!fullRegion)
    {
        const auto sourceView = image::ConstRgba8ImageView::create(
            normalized.width(),
            normalized.height(),
            normalized.bytesPerLine(),
            std::span<const std::uint8_t>{normalized.constBits(), static_cast<std::size_t>(normalized.sizeInBytes())});
        const auto destinationView = image::MutableRgba8ImageView::create(
            projected.width(),
            projected.height(),
            projected.bytesPerLine(),
            std::span<std::uint8_t>{projected.bits(), static_cast<std::size_t>(projected.sizeInBytes())});
        if (!sourceView || !destinationView ||
            geometry::applyPreviewProjection(*sourceView, *destinationView, plan.value()).hasError())
        {
            return failure("Preview source projection failed.");
        }
    }
    const develop::LocalExposureGridFieldView field{
        adjustments != nullptr ? *adjustments : std::span<const develop::LocalExposureAdjustment>{},
        full.value(),
        {plan.value().canonicalRegion, plan.value().outputSize, plan.value().outputInInput}};
    auto developed = adjustments != nullptr ? develop::qt_adapter::apply(projected, params, field, grantedCpuPermits)
                                            : develop::qt_adapter::apply(projected, params, grantedCpuPermits);
    if (developed.hasError())
    {
        return ProjectedPreviewResult::failure(developed.error());
    }
    const auto& output = plan.value().outputInInput;
    if (geometry::isFullRegion(plan.value().inputSize.width, plan.value().inputSize.height, output))
    {
        return ProjectedPreviewResult::success({std::move(developed.value()), plan.value()});
    }
    auto trimmed = geometry::qt_adapter::applyGeometry(developed.value(), output);
    if (!trimmed)
    {
        return failure("Preview output trim failed.");
    }
    return ProjectedPreviewResult::success({std::move(*trimmed), plan.value()});
}

}  // namespace

// 목적: 기존 global exact Preview 경로와 fast path 보존
// 입력: source/grid, global params와 CPU grant
// 출력: 기존 image와 sampling plan
ProjectedPreviewResult applyExactPreviewGeometry(const QImage& source,
                                                 const PreviewSourceGrid& grid,
                                                 const types::DevelopParams& params,
                                                 int grantedCpuPermits)
{
    return applyProjection(source, grid, params, grantedCpuPermits, nullptr);
}

// 목적: canonical local adjustments를 공통 exact projection에 전달
// 입력: source/grid, global params, borrowed adjustments와 CPU grant
// 출력: 마스크를 반영한 image와 동일 sampling plan
ProjectedPreviewResult applyExactPreviewGeometry(const QImage& source,
                                                 const PreviewSourceGrid& grid,
                                                 const types::DevelopParams& params,
                                                 std::span<const develop::LocalExposureAdjustment> adjustments,
                                                 int grantedCpuPermits)
{
    return applyProjection(source, grid, params, grantedCpuPermits, &adjustments);
}

}  // namespace flexraw::core::preview
