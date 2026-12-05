#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <vector>

#include <QImage>

#include "error.h"
#include "result.h"

namespace flexraw::core::develop
{

struct ClippingSummary
{
    quint64 shadowPixelCount{0};
    quint64 highlightPixelCount{0};
    quint64 pixelCount{0};
    quint64 nearShadowPixelCount{0};
    quint64 nearHighlightPixelCount{0};
};

enum class HardClippingClass : std::uint8_t
{
    None = 0,
    Shadow = 1,
    Highlight = 2,
};

struct HardClippingMap
{
    int width{0};
    int height{0};
    std::shared_ptr<const std::vector<std::uint8_t>> packedClasses;

    // 목적: hard clipping 위치 map이 pixel data를 포함하는지 확인
    // 입력: 없음
    // 출력: geometry와 packed data가 모두 있으면 false
    [[nodiscard]] bool isEmpty() const noexcept;

    // 목적: immutable 2-bit hard clipping data 전체 view 반환
    // 입력: 없음
    // 출력: row-major 4 pixel/byte packed data 또는 빈 span
    [[nodiscard]] std::span<const std::uint8_t> packedData() const noexcept;

    // 목적: 지정 Preview pixel의 hard clipping 분류 조회
    // 입력: column/row: 0부터 시작하는 pixel 좌표
    // 출력: 유효 좌표의 분류, 범위 밖이거나 malformed map이면 빈 값
    [[nodiscard]] std::optional<HardClippingClass> classificationAt(int column, int row) const noexcept;
};

struct ClippingAnalysis
{
    ClippingSummary summary;
    HardClippingMap hardClippingMap;
};

using ClippingSummaryResult = types::Result<ClippingSummary, types::CoreError>;
using ClippingAnalysisResult = types::Result<ClippingAnalysis, types::CoreError>;

// 목적: sRGB preview image에서 shadow와 highlight clipping pixel 수 계산
// 입력: sourceImage: 분석할 preview 이미지
// 출력: clipping pixel 수 또는 빈 이미지 오류
[[nodiscard]] ClippingSummaryResult calculateClippingSummary(const QImage& sourceImage);

// 목적: sRGB Final Preview에서 clipping 요약과 hard pixel 위치를 단일 scan으로 계산
// 입력: sourceImage: 분석할 preview 이미지
// 출력: clipping 요약과 2-bit packed hard 위치 map 또는 빈 이미지 오류
[[nodiscard]] ClippingAnalysisResult calculateClippingAnalysis(const QImage& sourceImage);

}  // namespace flexraw::core::develop
