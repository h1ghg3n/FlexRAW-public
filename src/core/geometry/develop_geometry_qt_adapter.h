#pragma once

#include <span>

#include <QImage>

#include "develop_qt_adapter.h"
#include "geometry_processing.h"

namespace flexraw::core::geometry::qt_adapter
{

// 목적: canonical crop과 Develop halo를 적용한 Qt compatibility processing chain 실행
// 입력: sourceImage/params: orientation 적용 후 image와 crop 포함 보정값, grantedCpuPermits: CPU 상한
// 출력: crop core와 동일한 Develop 결과 또는 기존 CoreError 의미
[[nodiscard]] develop::DevelopImageResult applyDevelopGeometry(const QImage& sourceImage,
                                                               const types::DevelopParams& params,
                                                               int grantedCpuPermits = 1);

// 목적: committed crop 기준 bounded source region에 필요한 halo만 포함해 Develop 실행
// 입력: sourceImage/params: full source와 recipe, region: crop-local output, grantedCpuPermits: CPU 상한
// 출력: region과 정확히 같은 크기의 Develop 결과 또는 기존 CoreError 의미
[[nodiscard]] develop::DevelopImageResult applyDevelopGeometryRegion(const QImage& sourceImage,
                                                                     const types::DevelopParams& params,
                                                                     const PixelRect& region,
                                                                     int grantedCpuPermits = 1);

// 목적: native detail의 canonical region과 halo에서 local exposure를 동일 위상으로 처리
// 입력: full oriented source, global params, parent-local region, canonical adjustments와 grant
// 출력: 요청 region 크기의 처리 결과 또는 기존 CoreError
[[nodiscard]] develop::DevelopImageResult applyDevelopGeometryRegion(
    const QImage& sourceImage,
    const types::DevelopParams& params,
    const PixelRect& region,
    std::span<const develop::LocalExposureAdjustment> adjustments,
    int grantedCpuPermits);

}  // namespace flexraw::core::geometry::qt_adapter
