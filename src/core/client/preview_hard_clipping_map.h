#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <vector>

namespace flexraw::core::client
{

enum class PreviewHardClippingClass : std::uint8_t
{
    None = 0,
    Shadow = 1,
    Highlight = 2,
};

class PreviewHardClippingMap final
{
public:
    // 목적: checked 2-bit hard clipping map 생성
    // 입력: width/height: Final Preview pixel 크기, packedClasses: row-major 4 pixel/byte 분류값
    // 출력: contract가 유효하면 shared immutable map, 아니면 빈 값
    [[nodiscard]] static std::optional<PreviewHardClippingMap> create(std::uint32_t width,
                                                                      std::uint32_t height,
                                                                      std::vector<std::uint8_t> packedClasses);

    // 목적: clipping map pixel 너비 반환
    // 입력: 없음
    // 출력: 0보다 큰 pixel 수
    [[nodiscard]] std::uint32_t width() const noexcept;

    // 목적: clipping map pixel 높이 반환
    // 입력: 없음
    // 출력: 0보다 큰 pixel 수
    [[nodiscard]] std::uint32_t height() const noexcept;

    // 목적: 지정 pixel의 hard clipping 분류 조회
    // 입력: column/row: 0부터 시작하는 Final Preview pixel 좌표
    // 출력: 유효 좌표의 분류, 범위 밖이면 빈 값
    [[nodiscard]] std::optional<PreviewHardClippingClass> classificationAt(std::uint32_t column,
                                                                           std::uint32_t row) const noexcept;

    // 목적: immutable packed clipping data 전체 view 반환
    // 입력: 없음
    // 출력: row-major 4 pixel/byte 2-bit 분류값
    [[nodiscard]] std::span<const std::uint8_t> packedClasses() const noexcept;

    // 목적: 두 clipping map의 geometry와 pixel 분류 동등성 비교
    // 입력: other: 비교할 map
    // 출력: geometry와 packed data가 같으면 true
    [[nodiscard]] bool operator==(const PreviewHardClippingMap& other) const noexcept;

private:
    // 목적: validation된 hard clipping map state 저장
    // 입력: width/height: geometry, packedClasses: 단독 소유 immutable buffer
    // 출력: create()만 구성할 수 있는 map
    PreviewHardClippingMap(std::uint32_t width, std::uint32_t height, std::vector<std::uint8_t> packedClasses);

    std::uint32_t m_width{0};
    std::uint32_t m_height{0};
    std::shared_ptr<const std::vector<std::uint8_t>> m_packedClasses;
};

}  // namespace flexraw::core::client
