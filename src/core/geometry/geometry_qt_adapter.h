#pragma once

#include <optional>

#include <QImage>

#include "geometry_processing.h"

namespace flexraw::core::geometry::qt_adapter
{

// 목적: Qt image에서 neutral pixel region을 동일 format의 독립 image로 투영
// 입력: sourceImage: orientation 적용 후 image, sourceRegion: 복사할 validated pixel rectangle
// 출력: 유효한 region이면 QImage copy, 아니면 빈 값
[[nodiscard]] std::optional<QImage> applyGeometry(const QImage& sourceImage, const PixelRect& sourceRegion);

// 목적: Qt image에 neutral right-angle user rotation을 적용
// 입력: sourceImage: source orientation 적용 후 image, rotation: 적용할 canonical rotation
// 출력: 유효한 source와 rotation이면 회전 image, 아니면 빈 값
[[nodiscard]] std::optional<QImage> applyRightAngleRotation(const QImage& sourceImage,
                                                            types::RightAngleRotation rotation);

}  // namespace flexraw::core::geometry::qt_adapter
