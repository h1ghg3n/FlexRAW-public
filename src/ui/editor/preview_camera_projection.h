#pragma once

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <utility>

#include <QPointF>
#include <QRectF>
#include <QSize>

#include "preview_presentation_client.h"

namespace flexraw::ui::editor
{

// 목적: Qt camera가 표현할 수 있는 받은 canonical descriptor인지 검사
// 입력: Core가 발급한 projection
// 출력: shape와 logical QSize 표현 범위가 유효하면 true
inline bool isDisplayableProjection(const core::client::PreviewFrameProjection& projection)
{
    return core::client::isValidPreviewFrameProjection(projection) &&
           projection.canonicalRegion.width <= static_cast<std::uint32_t>(std::numeric_limits<int>::max()) &&
           projection.canonicalRegion.height <= static_cast<std::uint32_t>(std::numeric_limits<int>::max());
}

// 목적: pixel 교체가 같은 GUI camera basis/region에 속하는지 비교
// 입력: 두 optional projection
// 출력: identity와 받은 geometry가 모두 같으면 true
inline bool sameCameraProjection(const std::optional<core::client::PreviewFrameProjection>& first,
                                 const std::optional<core::client::PreviewFrameProjection>& second)
{
    return first == second;
}

struct PreviewProjectionMapping
{
    core::client::PreviewFrameProjection projection;
    QRectF target;

    // 목적: canonical pixel edge를 실제 painted target의 widget 좌표로 변환
    // 입력: point: full canonical 좌표
    // 출력: region origin이 한 번만 반영된 widget 좌표
    QPointF toWidget(const QPointF& point) const
    {
        const auto& region = projection.canonicalRegion;
        return {target.left() + (point.x() - region.x) * target.width() / region.width,
                target.top() + (point.y() - region.y) * target.height() / region.height};
    }

    // 목적: widget 좌표를 full canonical pixel edge로 역변환
    // 입력: point: widget 좌표
    // 출력: clamp하지 않은 canonical 좌표
    QPointF toCanonical(const QPointF& point) const
    {
        const auto& region = projection.canonicalRegion;
        return {region.x + (point.x() - target.left()) * region.width / target.width(),
                region.y + (point.y() - target.top()) * region.height / target.height()};
    }

    // 목적: 받은 child canonical region을 같은 camera의 widget rectangle로 변환
    // 입력: region: child canonical pixel edge 범위
    // 출력: raster 크기와 무관한 painted target
    QRectF regionTarget(const core::types::PixelRect& region) const
    {
        return {toWidget({static_cast<qreal>(region.x), static_cast<qreal>(region.y)}),
                QSizeF(region.width * target.width() / projection.canonicalRegion.width,
                       region.height * target.height() / projection.canonicalRegion.height)};
    }

    // 목적: visible viewport를 parent-local bounded native detail 선택으로 변환
    // 입력: viewport: drawer를 제외한 widget 표시 영역
    // 출력: 최대 4096x4096 parent-local region 또는 빈 값
    std::optional<core::client::PreviewSourceRegion> visibleRegion(const QRectF& viewport) const
    {
        const auto visible = target.intersected(viewport);
        if (target.isEmpty() || visible.isEmpty() || !isDisplayableProjection(projection))
        {
            return std::nullopt;
        }
        const auto first = toCanonical(visible.topLeft());
        const auto last = toCanonical(visible.bottomRight());
        const auto& region = projection.canonicalRegion;
        const auto axis = [](double lower, double upper, std::uint32_t origin, std::uint32_t extent) {
            auto start = static_cast<std::uint32_t>(std::clamp(std::floor(lower - origin), 0.0, double(extent)));
            auto end = static_cast<std::uint32_t>(std::clamp(std::ceil(upper - origin), double(start), double(extent)));
            constexpr std::uint32_t Limit = 4096;
            if (end - start > Limit)
            {
                const auto center = start + (end - start) / 2;
                start = std::min(center > Limit / 2 ? center - Limit / 2 : 0, extent - Limit);
                end = start + Limit;
            }
            return std::pair{start, end - start};
        };
        const auto [x, width] = axis(first.x(), last.x(), region.x, region.width);
        const auto [y, height] = axis(first.y(), last.y(), region.y, region.height);
        return width && height ? std::optional{core::client::PreviewSourceRegion{x, y, width, height}} : std::nullopt;
    }
};

}  // namespace flexraw::ui::editor
