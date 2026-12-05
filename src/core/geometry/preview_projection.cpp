#include "preview_projection.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace flexraw::core::geometry
{
namespace
{

// 목적: 양수 rational extent를 overflow 없이 올림
// 입력: region/proxy/full의 양수 extent
// 출력: ceil(region*proxy/full)
std::uint32_t rasterExtent(std::uint32_t region, std::uint32_t proxy, std::uint32_t full) noexcept
{
    const std::uint64_t product = static_cast<std::uint64_t>(region) * proxy;
    return static_cast<std::uint32_t>((product - 1U) / full + 1U);
}

// 목적: source edge 안의 sample center 수만큼 같은 grid를 연장
// 입력: crop 바깥 canonical 여유, output density와 원하는 halo
// 출력: source border로 제한한 halo sample 수
std::uint32_t availableHalo(std::uint32_t space,
                            std::uint32_t output,
                            std::uint32_t region,
                            std::uint32_t requested) noexcept
{
    const std::uint64_t numerator = static_cast<std::uint64_t>(space) * output;
    const std::uint64_t count = numerator / region + ((numerator % region) * 2U >= region ? 1U : 0U);
    return static_cast<std::uint32_t>(std::min<std::uint64_t>(count, requested));
}

// 목적: exact output region의 density/halo integer plan 구성
// 입력: full/proxy geometry와 bounds를 검사할 canonical region/halo
// 출력: 유효한 plan 또는 geometry 오류
PreviewProjectionPlanResult makePlan(PixelSize full, PixelSize proxy, PixelRect region, std::uint32_t halo) noexcept
{
    const auto failure = [](GeometryProcessingErrorCode code) { return PreviewProjectionPlanResult::failure({code}); };
    if (full.width == 0 || full.height == 0 || proxy.width == 0 || proxy.height == 0 || proxy.width > full.width ||
        proxy.height > full.height || region.width == 0 || region.height == 0 || region.x > full.width ||
        region.y > full.height || region.width > full.width - region.x || region.height > full.height - region.y)
    {
        return failure(GeometryProcessingErrorCode::InvalidRegion);
    }
    const PixelSize output{rasterExtent(region.width, proxy.width, full.width),
                           rasterExtent(region.height, proxy.height, full.height)};
    const auto left = availableHalo(region.x, output.width, region.width, halo);
    const auto top = availableHalo(region.y, output.height, region.height, halo);
    const auto right = availableHalo(full.width - region.x - region.width, output.width, region.width, halo);
    const auto bottom = availableHalo(full.height - region.y - region.height, output.height, region.height, halo);
    const std::uint64_t inputWidth = static_cast<std::uint64_t>(left) + output.width + right;
    const std::uint64_t inputHeight = static_cast<std::uint64_t>(top) + output.height + bottom;
    if (inputWidth > std::numeric_limits<std::uint32_t>::max() ||
        inputHeight > std::numeric_limits<std::uint32_t>::max())
    {
        return failure(GeometryProcessingErrorCode::UnsupportedGeometry);
    }
    return PreviewProjectionPlanResult::success(
        {full,
         proxy,
         region,
         output,
         {static_cast<std::uint32_t>(inputWidth), static_cast<std::uint32_t>(inputHeight)},
         {left, top, output.width, output.height},
         halo});
}

// 목적: validated view의 backing storage overlap을 overflow-safe하게 확인
// 입력: source/destination byte span
// 출력: 하나라도 겹치거나 address 합이 표현 불가하면 true
bool overlaps(std::span<const std::uint8_t> source, std::span<std::uint8_t> destination) noexcept
{
    const auto sourceBegin = reinterpret_cast<std::uintptr_t>(source.data());
    const auto destinationBegin = reinterpret_cast<std::uintptr_t>(destination.data());
    if (sourceBegin > std::numeric_limits<std::uintptr_t>::max() - source.size() ||
        destinationBegin > std::numeric_limits<std::uintptr_t>::max() - destination.size())
    {
        return true;
    }
    return sourceBegin < destinationBegin + destination.size() && destinationBegin < sourceBegin + source.size();
}

// 목적: canonical sample center를 full proxy pixel-center index에 연결
// 입력: input grid index, output offset와 canonical/proxy extent
// 출력: full proxy border에서만 clamp한 finite index
double proxyIndex(std::uint32_t index,
                  std::uint32_t offset,
                  std::uint32_t origin,
                  std::uint32_t extent,
                  std::uint32_t output,
                  std::uint32_t proxy,
                  std::uint32_t full) noexcept
{
    const double center = origin + (static_cast<double>(index) - offset + 0.5) * extent / output;
    return std::clamp(center * proxy / full - 0.5, 0.0, static_cast<double>(proxy - 1U));
}

}  // namespace

// 목적: normalized crop을 full source에서 한 번 해석하고 Preview grid 계획
// 입력: canonical/proxy geometry, crop와 기존 Develop halo
// 출력: concrete sampling plan 또는 기존 neutral geometry 오류
PreviewProjectionPlanResult resolvePreviewProjectionPlan(PixelSize fullGeometry,
                                                         PixelSize proxyGeometry,
                                                         const types::NormalizedCrop& crop,
                                                         std::uint32_t halo) noexcept
{
    const auto cropPlan = resolveGeometryPlan(fullGeometry.width, fullGeometry.height, crop, 0);
    if (cropPlan.hasError())
    {
        return PreviewProjectionPlanResult::failure(cropPlan.error());
    }
    return makePlan(fullGeometry, proxyGeometry, cropPlan.value().developRegion, halo);
}

// 목적: output과 halo를 같은 pixel-center grid에서 sampling
// 입력: caller-owned RGBA8 view와 bounds/일관성을 재검증할 plan
// 출력: destination RGB/alpha 갱신 또는 write 전 geometry 오류
GeometryProcessingResult applyPreviewProjection(image::ConstRgba8ImageView source,
                                                image::MutableRgba8ImageView destination,
                                                const PreviewProjectionPlan& plan) noexcept
{
    const auto expected = makePlan(plan.fullGeometry, plan.proxyGeometry, plan.canonicalRegion, plan.halo);
    if (expected.hasError() || expected.value() != plan)
    {
        return GeometryProcessingResult::failure({GeometryProcessingErrorCode::InvalidRegion});
    }
    if (source.width() != plan.proxyGeometry.width || source.height() != plan.proxyGeometry.height ||
        destination.width() != plan.inputSize.width || destination.height() != plan.inputSize.height)
    {
        return GeometryProcessingResult::failure({GeometryProcessingErrorCode::GeometryMismatch});
    }
    if (overlaps(source.bytes(), destination.bytes()))
    {
        return GeometryProcessingResult::failure({GeometryProcessingErrorCode::AliasedStorage});
    }
    if (plan.fullGeometry == plan.proxyGeometry)
    {
        return applyGeometry(source,
                             destination,
                             {plan.canonicalRegion.x - plan.outputInInput.x,
                              plan.canonicalRegion.y - plan.outputInInput.y,
                              plan.inputSize.width,
                              plan.inputSize.height});
    }
    if (isFullRegion(plan.fullGeometry.width, plan.fullGeometry.height, plan.canonicalRegion))
    {
        return applyGeometry(source, destination, {0, 0, source.width(), source.height()});
    }
    for (std::uint32_t row = 0; row < destination.height(); ++row)
    {
        const double v = proxyIndex(row,
                                    plan.outputInInput.y,
                                    plan.canonicalRegion.y,
                                    plan.canonicalRegion.height,
                                    plan.outputSize.height,
                                    source.height(),
                                    plan.fullGeometry.height);
        const auto y0 = static_cast<std::uint32_t>(std::floor(v));
        const auto y1 = std::min(y0 + 1U, source.height() - 1U);
        const auto upper = source.rowBytes(y0);
        const auto lower = source.rowBytes(y1);
        auto target = destination.rowBytes(row);
        const double fy = v - y0;
        for (std::uint32_t column = 0; column < destination.width(); ++column)
        {
            const double u = proxyIndex(column,
                                        plan.outputInInput.x,
                                        plan.canonicalRegion.x,
                                        plan.canonicalRegion.width,
                                        plan.outputSize.width,
                                        source.width(),
                                        plan.fullGeometry.width);
            const auto x0 = static_cast<std::uint32_t>(std::floor(u));
            const auto x1 = std::min(x0 + 1U, source.width() - 1U);
            const double fx = u - x0;
            for (std::size_t channel = 0; channel < 4; ++channel)
            {
                const auto left = static_cast<std::size_t>(x0) * 4U + channel;
                const auto right = static_cast<std::size_t>(x1) * 4U + channel;
                const double top = upper[left] + fx * (static_cast<double>(upper[right]) - upper[left]);
                const double bottom = lower[left] + fx * (static_cast<double>(lower[right]) - lower[left]);
                const double value = top + fy * (bottom - top);
                target[static_cast<std::size_t>(column) * 4U + channel] =
                    static_cast<std::uint8_t>(std::floor(std::clamp(value, 0.0, 255.0) + 0.5));
            }
        }
    }
    return GeometryProcessingResult::success({});
}

}  // namespace flexraw::core::geometry
