#pragma once

#include <QImage>

#include "develop_params.h"
#include "error.h"
#include "local_exposure_field.h"
#include "result.h"

namespace flexraw::core::develop
{

using DevelopImageResult = types::Result<QImage, types::CoreError>;

namespace qt_adapter
{

// 목적: Qt QImage storage를 neutral RGBA8 Develop contract에 맞춰 처리
// 입력: sourceImage/params — Qt image와 보정값, grantedCpuPermits — caller가 허가한 CPU 상한
// 출력: 현상된 sRGB QImage 또는 기존 CoreError 의미
// 에러 처리: null image, 유효하지 않은 parameter 또는 permit 수는 Result, 메모리 부족은 예외
[[nodiscard]] DevelopImageResult apply(const QImage& sourceImage,
                                       const types::DevelopParams& params,
                                       int grantedCpuPermits = 1);

// 목적: Qt source를 canonical sampled local field와 함께 neutral Develop에 전달
// 입력: caller image/global params, synchronous borrowed field와 CPU grant
// 출력: source ownership을 유지한 image 또는 기존 CoreError
[[nodiscard]] DevelopImageResult apply(const QImage& sourceImage,
                                       const types::DevelopParams& params,
                                       const LocalExposureGridFieldView& localExposure,
                                       int grantedCpuPermits);

}  // namespace qt_adapter
}  // namespace flexraw::core::develop
