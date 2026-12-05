#include "local_mask_processing.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>

namespace flexraw::core::develop
{
namespace
{

// 목적: full geometry와 source-space sample의 유효성 검사
// 입력: sample: canonical full extent와 pixel edge 좌표
// 출력: 잘못된 입력의 error code 또는 빈 값
[[nodiscard]] std::optional<LocalMaskProcessingErrorCode> validateSample(const LocalMaskSourceSample& sample) noexcept
{
    if (sample.fullWidth == 0 || sample.fullHeight == 0)
    {
        return LocalMaskProcessingErrorCode::InvalidSourceGeometry;
    }
    if (!std::isfinite(sample.x) || !std::isfinite(sample.y) || sample.x < 0.0 || sample.y < 0.0 ||
        sample.x > sample.fullWidth || sample.y > sample.fullHeight)
    {
        return LocalMaskProcessingErrorCode::InvalidSamplePoint;
    }
    return std::nullopt;
}

// 목적: mask anchor의 finite 여부 검사
// 입력: point: 화면 밖도 허용하는 normalized anchor
// 출력: 두 좌표가 finite이면 true
[[nodiscard]] bool isFinitePoint(const LocalMaskPoint& point) noexcept
{
    return std::isfinite(point.x) && std::isfinite(point.y);
}

// 목적: finite coverage에 반전과 최종 범위 제한 적용
// 입력: coverage: 계산된 mask 영향도, inverted: 반전 여부
// 출력: [0, 1] coverage 또는 non-finite 오류
[[nodiscard]] LocalMaskCoverageResult finishCoverage(const double coverage, const bool inverted) noexcept
{
    if (!std::isfinite(coverage))
    {
        return LocalMaskCoverageResult::failure({LocalMaskProcessingErrorCode::NonFiniteResult});
    }
    const double bounded = std::clamp(coverage, 0.0, 1.0);
    return LocalMaskCoverageResult::success(inverted ? 1.0 - bounded : bounded);
}

}  // namespace

LocalMaskCoverageResult calculateLocalMaskCoverage(const LinearGradientMask& mask,
                                                   const LocalMaskSourceSample& sample) noexcept
{
    if (const auto issue = validateSample(sample))
    {
        return LocalMaskCoverageResult::failure({*issue});
    }
    if (!isFinitePoint(mask.start) || !isFinitePoint(mask.end))
    {
        return LocalMaskCoverageResult::failure({LocalMaskProcessingErrorCode::InvalidMaskGeometry});
    }

    const double startX = mask.start.x * sample.fullWidth;
    const double startY = mask.start.y * sample.fullHeight;
    const double endX = mask.end.x * sample.fullWidth;
    const double endY = mask.end.y * sample.fullHeight;
    const double deltaX = endX - startX;
    const double deltaY = endY - startY;
    const double length = std::hypot(deltaX, deltaY);
    if (!std::isfinite(startX) || !std::isfinite(startY) || !std::isfinite(endX) || !std::isfinite(endY) ||
        !std::isfinite(length) || length <= 0.0)
    {
        return LocalMaskCoverageResult::failure({LocalMaskProcessingErrorCode::InvalidMaskGeometry});
    }

    // 제곱 거리의 overflow를 피하면서 같은 pixel metric projection을 계산합니다.
    const double coverage =
        ((sample.x - startX) / length) * (deltaX / length) + ((sample.y - startY) / length) * (deltaY / length);
    return finishCoverage(coverage, mask.inverted);
}

LocalMaskCoverageResult calculateLocalMaskCoverage(const RadialGradientMask& mask,
                                                   const LocalMaskSourceSample& sample) noexcept
{
    if (const auto issue = validateSample(sample))
    {
        return LocalMaskCoverageResult::failure({*issue});
    }
    if (!isFinitePoint(mask.center) || !std::isfinite(mask.radiusX) || !std::isfinite(mask.radiusY) ||
        mask.radiusX <= 0.0 || mask.radiusY <= 0.0 || !std::isfinite(mask.rotationRadians) ||
        !std::isfinite(mask.feather) || mask.feather < 0.0 || mask.feather > 1.0)
    {
        return LocalMaskCoverageResult::failure({LocalMaskProcessingErrorCode::InvalidMaskGeometry});
    }

    const double centerX = mask.center.x * sample.fullWidth;
    const double centerY = mask.center.y * sample.fullHeight;
    const double radiusX = mask.radiusX * sample.fullWidth;
    const double radiusY = mask.radiusY * sample.fullHeight;
    if (!std::isfinite(centerX) || !std::isfinite(centerY) || !std::isfinite(radiusX) || !std::isfinite(radiusY))
    {
        return LocalMaskCoverageResult::failure({LocalMaskProcessingErrorCode::InvalidMaskGeometry});
    }

    const double cosine = std::cos(mask.rotationRadians);
    const double sine = std::sin(mask.rotationRadians);
    const double offsetX = sample.x - centerX;
    const double offsetY = sample.y - centerY;
    const double ellipseX = (cosine * offsetX + sine * offsetY) / radiusX;
    const double ellipseY = (-sine * offsetX + cosine * offsetY) / radiusY;
    const double radius = std::hypot(ellipseX, ellipseY);
    if (!std::isfinite(radius))
    {
        return LocalMaskCoverageResult::failure({LocalMaskProcessingErrorCode::NonFiniteResult});
    }

    double coverage = radius <= 1.0 ? 1.0 : 0.0;
    if (mask.feather > 0.0)
    {
        const double transition = std::clamp((1.0 - radius) / mask.feather, 0.0, 1.0);
        coverage = transition * transition * (3.0 - 2.0 * transition);
    }
    return finishCoverage(coverage, mask.inverted);
}

LocalExposureResult applyLocalExposure(const float linearValue, const float exposureEv, const double coverage) noexcept
{
    if (!std::isfinite(linearValue) || !std::isfinite(exposureEv) || !std::isfinite(coverage) || coverage < 0.0 ||
        coverage > 1.0)
    {
        return LocalExposureResult::failure({LocalMaskProcessingErrorCode::InvalidExposureParameters});
    }
    if (coverage == 0.0 || exposureEv == 0.0F)
    {
        return LocalExposureResult::success(linearValue);
    }

    const double gain = std::exp2(static_cast<double>(exposureEv) * coverage);
    const double adjusted = static_cast<double>(linearValue) * gain;
    if (!std::isfinite(gain) || !std::isfinite(adjusted) || std::abs(adjusted) > std::numeric_limits<float>::max())
    {
        return LocalExposureResult::failure({LocalMaskProcessingErrorCode::NonFiniteResult});
    }
    return LocalExposureResult::success(static_cast<float>(adjusted));
}

}  // namespace flexraw::core::develop
