#pragma once

#include <cstdint>
#include <variant>

#include "develop_params.h"
#include "local_exposure_field.h"
#include "result.h"
#include "rgba8_image_view.h"

namespace flexraw::core::develop
{

enum class DevelopProcessingErrorCode : std::uint8_t
{
    InvalidParameters,
    InvalidExecutionGrant,
    GeometryMismatch,
    AliasedStorage,
    UnsupportedGeometry,
    InvalidLocalExposureField,
    InvalidLocalExposureRegion,
    NonFiniteLocalExposure,
};

struct DevelopProcessingError
{
    DevelopProcessingErrorCode code{DevelopProcessingErrorCode::InvalidParameters};

    [[nodiscard]] bool operator==(const DevelopProcessingError& other) const = default;
};

using DevelopProcessingResult = types::Result<std::monostate, DevelopProcessingError>;

// 목적: caller-owned RGBA8/sRGB source를 별도 destination에 Develop semantics로 처리
// 입력: source/destination: non-overlapping validated view, params: 보정값, grantedCpuPermits: 허가된 CPU 상한
// 출력: destination 갱신 성공 또는 neutral processing 오류, 메모리 부족은 예외
[[nodiscard]] DevelopProcessingResult applyDevelop(image::ConstRgba8ImageView source,
                                                   image::MutableRgba8ImageView destination,
                                                   const types::DevelopParams& params,
                                                   int grantedCpuPermits);

// 목적: 기존 Develop의 Dehaze 뒤/sRGB8 projection 앞에 canonical local exposure 적용
// 입력: non-alias RGBA8 view, global params, 호출 동안 빌린 1:1 field와 CPU grant
// 출력: 성공 또는 typed 오류; 계산 중 실패한 destination은 폐기하고 source는 유지
[[nodiscard]] DevelopProcessingResult applyDevelop(image::ConstRgba8ImageView source,
                                                   image::MutableRgba8ImageView destination,
                                                   const types::DevelopParams& params,
                                                   const LocalExposureFieldView& localExposure,
                                                   int grantedCpuPermits);

// 목적: output과 halo의 canonical sampling phase로 local exposure를 적용
// 입력: non-alias RGBA8 input, global params, borrowed native/축소 grid field와 CPU grant
// 출력: 성공 또는 typed 오류; 구조 오류는 write 전 실패, 계산 오류의 destination은 폐기
[[nodiscard]] DevelopProcessingResult applyDevelop(image::ConstRgba8ImageView source,
                                                   image::MutableRgba8ImageView destination,
                                                   const types::DevelopParams& params,
                                                   const LocalExposureGridFieldView& localExposure,
                                                   int grantedCpuPermits);

// 목적: Develop parameter와 image 높이에서 실제 사용할 수 있는 최대 CPU permit 수 계산
// 입력: imageHeight/params — processing geometry와 활성화된 neighborhood 보정
// 출력: 현재 bounded decomposition이 활용할 수 있는 1 이상의 permit 수
[[nodiscard]] int maximumUsefulDevelopCpuPermits(int imageHeight, const types::DevelopParams& params);

// 목적: crop core와 동일한 Develop 결과를 얻기 위해 source에서 필요한 누적 neighborhood radius 계산
// 입력: params: 활성화된 NR, Clarity, Sharpening parameter
// 출력: source crop 각 변에서 추가로 보존해야 할 pixel 수
[[nodiscard]] std::uint32_t requiredDevelopInputHalo(const types::DevelopParams& params) noexcept;

}  // namespace flexraw::core::develop
