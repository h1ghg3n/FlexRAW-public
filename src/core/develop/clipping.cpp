#include "clipping.h"

#include <limits>
#include <utility>

namespace flexraw::core::develop
{
namespace
{

constexpr uchar ShadowClipThreshold = 2;
constexpr uchar HighlightClipThreshold = 253;
constexpr uchar NearShadowClipThreshold = 8;
constexpr uchar NearHighlightClipThreshold = 247;
constexpr std::size_t PixelsPerPackedByte = 4;
constexpr std::size_t BitsPerPixel = 2;
constexpr std::uint8_t ClassificationMask = 0x03;

// 목적: clipping 분석 실패를 설명하는 InvalidArgument 오류 생성
// 입력: message: 호출자에게 전달할 오류 설명
// 출력: InvalidArgument로 분류된 CoreError 값
[[nodiscard]] types::CoreError makeInvalidArgumentError(const QString& message)
{
    return {types::ErrorCode::InvalidArgument, message};
}

// 목적: RGB pixel이 shadow clipping 기준을 만족하는지 판정
// 입력: red/green/blue: 0~255 범위의 sRGB encoded channel 값
// 출력: 모든 channel이 shadow threshold 이하이면 true
[[nodiscard]] bool isShadowClipped(uchar red, uchar green, uchar blue)
{
    return red <= ShadowClipThreshold && green <= ShadowClipThreshold && blue <= ShadowClipThreshold;
}

// 목적: RGB pixel이 highlight clipping 기준을 만족하는지 판정
// 입력: red/green/blue: 0~255 범위의 sRGB encoded channel 값
// 출력: 하나 이상의 channel이 highlight threshold 이상이면 true
[[nodiscard]] bool isHighlightClipped(uchar red, uchar green, uchar blue)
{
    return red >= HighlightClipThreshold || green >= HighlightClipThreshold || blue >= HighlightClipThreshold;
}

// 목적: RGB pixel이 hard clipping을 제외한 near-shadow 기준을 만족하는지 판정
// 입력: red/green/blue: 0~255 범위의 sRGB encoded channel 값
// 출력: 모든 channel이 near-shadow threshold 이하이면 true
[[nodiscard]] bool isNearShadowClipped(uchar red, uchar green, uchar blue)
{
    return red <= NearShadowClipThreshold && green <= NearShadowClipThreshold && blue <= NearShadowClipThreshold;
}

// 목적: RGB pixel이 hard clipping을 제외한 near-highlight 기준을 만족하는지 판정
// 입력: red/green/blue: 0~255 범위의 sRGB encoded channel 값
// 출력: 하나 이상의 channel이 near-highlight threshold 이상이면 true
[[nodiscard]] bool isNearHighlightClipped(uchar red, uchar green, uchar blue)
{
    return red >= NearHighlightClipThreshold || green >= NearHighlightClipThreshold ||
           blue >= NearHighlightClipThreshold;
}

// 목적: packed hard clipping map에 linear pixel index의 분류 기록
// 입력: packedClasses: 수정할 2-bit map, pixelIndex: row-major index, classification: hard 분류
// 출력: 없음
void setHardClippingClass(std::vector<std::uint8_t>& packedClasses,
                          std::size_t pixelIndex,
                          HardClippingClass classification)
{
    const std::size_t byteIndex = pixelIndex / PixelsPerPackedByte;
    const std::size_t bitOffset = (pixelIndex % PixelsPerPackedByte) * BitsPerPixel;
    packedClasses[byteIndex] |= static_cast<std::uint8_t>(static_cast<std::uint8_t>(classification) << bitOffset);
}

// 목적: clipping summary와 optional hard 위치 map을 같은 pixel scan에서 계산
// 입력: sourceImage: 분석할 image, includeHardMap: 2-bit 위치 map 생성 여부
// 출력: clipping 분석 결과 또는 source validation 오류
[[nodiscard]] ClippingAnalysisResult analyzeClipping(const QImage& sourceImage, bool includeHardMap)
{
    if (sourceImage.isNull())
    {
        return ClippingAnalysisResult::failure(
            makeInvalidArgumentError(QStringLiteral("Clipping source image is null.")));
    }

    const QImage rgbaImage = sourceImage.convertToFormat(QImage::Format_RGBA8888);
    if (rgbaImage.isNull())
    {
        return ClippingAnalysisResult::failure(
            makeInvalidArgumentError(QStringLiteral("Unable to convert clipping source image.")));
    }

    ClippingAnalysis analysis;
    analysis.summary.pixelCount = static_cast<quint64>(rgbaImage.width()) * static_cast<quint64>(rgbaImage.height());
    std::vector<std::uint8_t> packedClasses;
    if (includeHardMap)
    {
        const quint64 packedByteCount = (analysis.summary.pixelCount + PixelsPerPackedByte - 1) / PixelsPerPackedByte;
        if (packedByteCount > std::numeric_limits<std::size_t>::max())
        {
            return ClippingAnalysisResult::failure(
                makeInvalidArgumentError(QStringLiteral("Clipping source image is too large.")));
        }

        analysis.hardClippingMap.width = rgbaImage.width();
        analysis.hardClippingMap.height = rgbaImage.height();
        packedClasses.resize(static_cast<std::size_t>(packedByteCount), 0);
    }

    std::size_t pixelIndex = 0;
    for (int row = 0; row < rgbaImage.height(); ++row)
    {
        const uchar* pixels = rgbaImage.constScanLine(row);

        for (int column = 0; column < rgbaImage.width(); ++column, ++pixelIndex)
        {
            const uchar* pixel = pixels + column * 4;
            HardClippingClass hardClassification = HardClippingClass::None;
            if (isShadowClipped(pixel[0], pixel[1], pixel[2]))
            {
                ++analysis.summary.shadowPixelCount;
                hardClassification = HardClippingClass::Shadow;
            }
            else if (isNearShadowClipped(pixel[0], pixel[1], pixel[2]))
            {
                ++analysis.summary.nearShadowPixelCount;
            }

            if (isHighlightClipped(pixel[0], pixel[1], pixel[2]))
            {
                ++analysis.summary.highlightPixelCount;
                hardClassification = HardClippingClass::Highlight;
            }
            else if (isNearHighlightClipped(pixel[0], pixel[1], pixel[2]))
            {
                ++analysis.summary.nearHighlightPixelCount;
            }

            if (includeHardMap && hardClassification != HardClippingClass::None)
            {
                setHardClippingClass(packedClasses, pixelIndex, hardClassification);
            }
        }
    }

    if (includeHardMap)
    {
        analysis.hardClippingMap.packedClasses =
            std::make_shared<const std::vector<std::uint8_t>>(std::move(packedClasses));
    }

    return ClippingAnalysisResult::success(std::move(analysis));
}

}  // namespace

// 목적: hard clipping 위치 map이 pixel data를 포함하는지 확인
// 입력: 없음
// 출력: geometry와 packed data가 모두 있으면 false
bool HardClippingMap::isEmpty() const noexcept
{
    return width <= 0 || height <= 0 || packedClasses == nullptr || packedClasses->empty();
}

// 목적: immutable 2-bit hard clipping data 전체 view 반환
// 입력: 없음
// 출력: row-major 4 pixel/byte packed data 또는 빈 span
std::span<const std::uint8_t> HardClippingMap::packedData() const noexcept
{
    if (packedClasses == nullptr)
    {
        return {};
    }
    return {packedClasses->data(), packedClasses->size()};
}

// 목적: 지정 Preview pixel의 hard clipping 분류 조회
// 입력: column/row: 0부터 시작하는 pixel 좌표
// 출력: 유효 좌표의 분류, 범위 밖이거나 malformed map이면 빈 값
std::optional<HardClippingClass> HardClippingMap::classificationAt(int column, int row) const noexcept
{
    if (column < 0 || row < 0 || column >= width || row >= height)
    {
        return std::nullopt;
    }

    const std::size_t pixelIndex =
        static_cast<std::size_t>(row) * static_cast<std::size_t>(width) + static_cast<std::size_t>(column);
    const std::size_t byteIndex = pixelIndex / PixelsPerPackedByte;
    const std::span<const std::uint8_t> packed = packedData();
    if (byteIndex >= packed.size())
    {
        return std::nullopt;
    }

    const std::size_t bitOffset = (pixelIndex % PixelsPerPackedByte) * BitsPerPixel;
    const std::uint8_t code = static_cast<std::uint8_t>((packed[byteIndex] >> bitOffset) & ClassificationMask);
    if (code > static_cast<std::uint8_t>(HardClippingClass::Highlight))
    {
        return std::nullopt;
    }
    return static_cast<HardClippingClass>(code);
}

// 목적: sRGB preview image에서 shadow와 highlight clipping pixel 수 계산
// 입력: sourceImage: 분석할 preview 이미지
// 출력: clipping pixel 수 또는 빈 이미지 오류
ClippingSummaryResult calculateClippingSummary(const QImage& sourceImage)
{
    const ClippingAnalysisResult analysis = analyzeClipping(sourceImage, false);
    if (analysis.hasError())
    {
        return ClippingSummaryResult::failure(analysis.error());
    }

    return ClippingSummaryResult::success(analysis.value().summary);
}

// 목적: sRGB Final Preview에서 clipping 요약과 hard pixel 위치를 단일 scan으로 계산
// 입력: sourceImage: 분석할 preview 이미지
// 출력: clipping 요약과 2-bit packed hard 위치 map 또는 빈 이미지 오류
ClippingAnalysisResult calculateClippingAnalysis(const QImage& sourceImage)
{
    return analyzeClipping(sourceImage, true);
}

}  // namespace flexraw::core::develop
