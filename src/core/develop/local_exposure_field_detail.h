#pragma once

#include <variant>
#include <vector>

#include "local_exposure_field.h"
#include "local_mask_processing.h"

namespace flexraw::core::develop::detail
{

struct PreparedLinearCoverage
{
    double startX;
    double startY;
    double length;
    double unitX;
    double unitY;
    bool inverted;
};

struct PreparedRadialCoverage
{
    double centerX;
    double centerY;
    double radiusX;
    double radiusY;
    double cosine;
    double sine;
    double feather;
    bool inverted;
};

struct PreparedLocalExposureAdjustment
{
    std::variant<PreparedLinearCoverage, PreparedRadialCoverage> geometry;
    double exposureEv;
};

// Private request scratch이며 public storage/precision contract가 아닙니다.
struct PreparedLocalExposureField
{
    types::PixelSize inputSize;
    std::variant<types::PixelRect, LocalExposureSamplingGrid> sampling;
    std::vector<PreparedLocalExposureAdjustment> adjustments;
};

using LocalExposurePreparationResult = types::Result<PreparedLocalExposureField, LocalMaskProcessingError>;
using LocalExposureGainResult = types::Result<double, LocalMaskProcessingError>;

// 목적: 1:1 canonical region과 모든 adjustment를 검증하고 mask별 고정 계수 준비
// 입력: borrowed field와 실제 RGBA8 view 크기
// 출력: effective mask 수에 비례하는 scratch 또는 구조화된 오류
[[nodiscard]] LocalExposurePreparationResult prepareLocalExposureField(const LocalExposureFieldView& field,
                                                                       std::uint32_t width,
                                                                       std::uint32_t height);

// 목적: scaled/halo grid의 실제 input sample과 모든 adjustment 검증
// 입력: borrowed grid field와 실제 RGBA8 input 크기
// 출력: native 의미를 공유하는 request scratch 또는 구조화된 오류
[[nodiscard]] LocalExposurePreparationResult prepareLocalExposureGridField(const LocalExposureGridFieldView& field,
                                                                           std::uint32_t width,
                                                                           std::uint32_t height);

// 목적: absolute pixel center에서 EV×coverage를 stored order로 합산
// 입력: 검증된 native/grid field와 input-local pixel index
// 출력: RGB에 공통 적용할 exp2 gain 또는 non-finite 오류
[[nodiscard]] LocalExposureGainResult calculateLocalExposureGain(const PreparedLocalExposureField& field,
                                                                 std::uint32_t column,
                                                                 std::uint32_t row) noexcept;

}  // namespace flexraw::core::develop::detail
