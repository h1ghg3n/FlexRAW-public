#pragma once

#include <span>

#include <QImage>

#include "develop_qt_adapter.h"
#include "preview_projection.h"
#include "preview_source_grid.h"

namespace flexraw::core::preview
{

struct ProjectedPreviewImage
{
    QImage image;
    geometry::PreviewProjectionPlan plan;
};

using ProjectedPreviewResult = types::Result<ProjectedPreviewImage, types::CoreError>;

// 목적: 검증된 full proxy를 exact canonical crop/halo에 투영한 뒤 기존 Develop 실행
// 입력: orientation 적용 proxy/grid, global recipe와 기존 CPU grant
// 출력: halo를 제거한 image와 실제 sampling plan 또는 기존 CoreError
[[nodiscard]] ProjectedPreviewResult applyExactPreviewGeometry(const QImage& source,
                                                               const PreviewSourceGrid& grid,
                                                               const types::DevelopParams& params,
                                                               int grantedCpuPermits);

// 목적: exact canonical output/halo의 같은 sample grid에서 local exposure 처리
// 입력: 검증된 source/grid, global params, projected canonical adjustments와 CPU grant
// 출력: 기존 projection plan과 local exposure를 포함한 image
[[nodiscard]] ProjectedPreviewResult applyExactPreviewGeometry(
    const QImage& source,
    const PreviewSourceGrid& grid,
    const types::DevelopParams& params,
    std::span<const develop::LocalExposureAdjustment> adjustments,
    int grantedCpuPermits);

}  // namespace flexraw::core::preview
