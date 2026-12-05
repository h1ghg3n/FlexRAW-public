#include "preview_hard_clipping_map.h"

#include <limits>
#include <utility>

namespace flexraw::core::client
{
namespace
{

constexpr std::size_t PixelsPerByte = 4;
constexpr std::size_t BitsPerPixel = 2;
constexpr std::uint8_t ClassificationMask = 0x03;

// 목적: packed clipping data에서 linear pixel index의 2-bit code 조회
// 입력: packedClasses: packed data, pixelIndex: row-major pixel index
// 출력: 0~3 범위의 classification code
[[nodiscard]] std::uint8_t classificationCodeAt(std::span<const std::uint8_t> packedClasses,
                                                std::size_t pixelIndex) noexcept
{
    const std::size_t byteIndex = pixelIndex / PixelsPerByte;
    const std::size_t bitOffset = (pixelIndex % PixelsPerByte) * BitsPerPixel;
    return static_cast<std::uint8_t>((packedClasses[byteIndex] >> bitOffset) & ClassificationMask);
}

}  // namespace

// 목적: checked 2-bit hard clipping map 생성
// 입력: width/height: Final Preview pixel 크기, packedClasses: row-major 4 pixel/byte 분류값
// 출력: contract가 유효하면 shared immutable map, 아니면 빈 값
std::optional<PreviewHardClippingMap> PreviewHardClippingMap::create(std::uint32_t width,
                                                                     std::uint32_t height,
                                                                     std::vector<std::uint8_t> packedClasses)
{
    if (width == 0 || height == 0 || width > std::numeric_limits<std::size_t>::max() / height)
    {
        return std::nullopt;
    }

    const std::size_t pixelCount = static_cast<std::size_t>(width) * height;
    const std::size_t requiredByteCount = (pixelCount + PixelsPerByte - 1) / PixelsPerByte;
    if (packedClasses.size() != requiredByteCount)
    {
        return std::nullopt;
    }

    for (std::size_t pixelIndex = 0; pixelIndex < requiredByteCount * PixelsPerByte; ++pixelIndex)
    {
        const std::uint8_t code = classificationCodeAt(packedClasses, pixelIndex);
        if ((pixelIndex < pixelCount && code > static_cast<std::uint8_t>(PreviewHardClippingClass::Highlight)) ||
            (pixelIndex >= pixelCount && code != 0))
        {
            return std::nullopt;
        }
    }

    return PreviewHardClippingMap(width, height, std::move(packedClasses));
}

// 목적: clipping map pixel 너비 반환
// 입력: 없음
// 출력: 0보다 큰 pixel 수
std::uint32_t PreviewHardClippingMap::width() const noexcept
{
    return m_width;
}

// 목적: clipping map pixel 높이 반환
// 입력: 없음
// 출력: 0보다 큰 pixel 수
std::uint32_t PreviewHardClippingMap::height() const noexcept
{
    return m_height;
}

// 목적: 지정 pixel의 hard clipping 분류 조회
// 입력: column/row: 0부터 시작하는 Final Preview pixel 좌표
// 출력: 유효 좌표의 분류, 범위 밖이면 빈 값
std::optional<PreviewHardClippingClass> PreviewHardClippingMap::classificationAt(std::uint32_t column,
                                                                                 std::uint32_t row) const noexcept
{
    if (column >= m_width || row >= m_height)
    {
        return std::nullopt;
    }

    const std::size_t pixelIndex = static_cast<std::size_t>(row) * m_width + column;
    return static_cast<PreviewHardClippingClass>(classificationCodeAt(packedClasses(), pixelIndex));
}

// 목적: immutable packed clipping data 전체 view 반환
// 입력: 없음
// 출력: row-major 4 pixel/byte 2-bit 분류값
std::span<const std::uint8_t> PreviewHardClippingMap::packedClasses() const noexcept
{
    return {m_packedClasses->data(), m_packedClasses->size()};
}

// 목적: 두 clipping map의 geometry와 pixel 분류 동등성 비교
// 입력: other: 비교할 map
// 출력: geometry와 packed data가 같으면 true
bool PreviewHardClippingMap::operator==(const PreviewHardClippingMap& other) const noexcept
{
    return m_width == other.m_width && m_height == other.m_height && *m_packedClasses == *other.m_packedClasses;
}

// 목적: validation된 hard clipping map state 저장
// 입력: width/height: geometry, packedClasses: 단독 소유 immutable buffer
// 출력: create()만 구성할 수 있는 map
PreviewHardClippingMap::PreviewHardClippingMap(std::uint32_t width,
                                               std::uint32_t height,
                                               std::vector<std::uint8_t> packedClasses)
    : m_width(width),
      m_height(height),
      m_packedClasses(std::make_shared<const std::vector<std::uint8_t>>(std::move(packedClasses)))
{}

}  // namespace flexraw::core::client
