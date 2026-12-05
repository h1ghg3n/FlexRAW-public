#pragma once

#include <cstdint>

#include "local_mask.h"
#include "result.h"

namespace flexraw::core::develop
{

// 계산 좌표는 source orientation/user right-angle rotation 적용 후, committed crop 전 canonical full frame입니다.
// Geometry는 좌상단 (0, 0), 우하단 (1, 1)의 normalized outer edge이며 +x는 오른쪽, +y는 아래쪽입니다.
// 화면 밖 anchor도 허용하며 거리와 회전은 full frame의 pixel metric으로 계산합니다. 저장 좌표/schema는 별도 계약입니다.
using types::LinearGradientMask;
using types::LocalMaskPoint;
using types::RadialGradientMask;

// x/y는 canonical full frame의 pixel edge 좌표입니다. Pixel 중심은 (column + 0.5, row + 0.5)입니다.
// 수학적 outer edge sample도 허용하지만 마지막 raster 중심은 (width - 0.5, height - 0.5)입니다.
// Crop/detail/stripe 호출자도 region-local 좌표가 아닌 full frame의 절대 sample 좌표를 전달합니다.
struct LocalMaskSourceSample
{
    std::uint32_t fullWidth{0};
    std::uint32_t fullHeight{0};
    double x{0.0};
    double y{0.0};
};

enum class LocalMaskProcessingErrorCode : std::uint8_t
{
    InvalidSourceGeometry,
    InvalidSamplePoint,
    InvalidMaskGeometry,
    InvalidExposureParameters,
    NonFiniteResult,
};

struct LocalMaskProcessingError
{
    LocalMaskProcessingErrorCode code{LocalMaskProcessingErrorCode::InvalidMaskGeometry};

    [[nodiscard]] bool operator==(const LocalMaskProcessingError& other) const = default;
};

using LocalMaskCoverageResult = types::Result<double, LocalMaskProcessingError>;
using LocalExposureResult = types::Result<float, LocalMaskProcessingError>;

// 목적: 시작점 0에서 끝점 1로 전이하는 선형 mask의 scalar coverage 계산
// 입력: mask: normalized anchor와 반전, sample: canonical full geometry와 절대 pixel 좌표
// 출력: clamp된 [0, 1] coverage 또는 invalid/표현 불가 오류; allocation과 image write 없음
[[nodiscard]] LocalMaskCoverageResult calculateLocalMaskCoverage(const LinearGradientMask& mask,
                                                                 const LocalMaskSourceSample& sample) noexcept;

// 목적: 회전 ellipse의 내부에서 외부로 감소하는 방사형 mask의 scalar coverage 계산
// 입력: mask: normalized center/반경, pixel metric 회전과 [0, 1] feather, sample: full-frame pixel 좌표
// 출력: [0, 1] coverage; feather 0은 경계를 포함하는 hard ellipse, 양수는 smoothstep 전이
[[nodiscard]] LocalMaskCoverageResult calculateLocalMaskCoverage(const RadialGradientMask& mask,
                                                                 const LocalMaskSourceSample& sample) noexcept;

// 목적: linear-light channel에 coverage로 가중한 노출 배율 적용
// 입력: finite linearValue/exposureEv와 [0, 1] coverage; RGB 각 channel에 같은 coverage 사용
// 출력: linearValue * 2^(exposureEv * coverage) 또는 오류; clamp/quantization 없이 0 효과는 bit 보존
[[nodiscard]] LocalExposureResult applyLocalExposure(float linearValue, float exposureEv, double coverage) noexcept;

}  // namespace flexraw::core::develop
