#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <compare>
#include <cstdint>
#include <optional>
#include <variant>
#include <vector>

namespace flexraw::core::types
{

struct LocalMaskPoint
{
    double x{0.0};
    double y{0.0};

    bool operator==(const LocalMaskPoint&) const = default;
};

struct LinearGradientMask
{
    // start=0부터 end=1까지 pixel metric으로 투영하며 반전은 최종 coverage에만 적용합니다.
    LocalMaskPoint start{0.25, 0.5};
    LocalMaskPoint end{0.75, 0.5};
    bool inverted{false};

    bool operator==(const LinearGradientMask&) const = default;
};

struct RadialGradientMask
{
    LocalMaskPoint center{0.5, 0.5};
    // 각 반경은 해당 frame width/height로 따로 환산합니다. 같은 normalized 반경은 원을 뜻하지 않습니다.
    double radiusX{0.25};
    double radiusY{0.25};
    // y-down 좌표에서 양수는 시계 방향입니다. Feather는 ellipse 내부의 smoothstep 전이 폭입니다.
    double rotationRadians{0.0};
    double feather{1.0};
    bool inverted{false};

    bool operator==(const RadialGradientMask&) const = default;
};

using LocalMaskGeometry = std::variant<LinearGradientMask, RadialGradientMask>;

struct LocalMaskId
{
    std::array<std::uint8_t, 16> bytes{};

    auto operator<=>(const LocalMaskId&) const = default;
};

// source orientation 적용 후/user rotation 전 basis입니다. 경로나 session generation을 identity로 쓰지 않습니다.
struct LocalMaskSourceBasis
{
    std::int64_t sizeBytes{0};
    std::int64_t modifiedAtMs{0};
    std::optional<std::array<std::uint8_t, 32>> sha256;
    std::uint32_t width{0};
    std::uint32_t height{0};
    std::uint8_t orientation{1};

    bool operator==(const LocalMaskSourceBasis&) const = default;
};

struct LocalExposureMask
{
    LocalMaskId id;
    bool enabled{true};
    LocalMaskGeometry geometry;
    float exposureEv{0.0F};

    bool operator==(const LocalExposureMask&) const = default;
};

struct LocalMaskDocument
{
    std::optional<LocalMaskSourceBasis> sourceBasis;
    std::vector<LocalExposureMask> masks;

    bool operator==(const LocalMaskDocument&) const = default;
};

// 목적: opaque mask UUID가 예약된 빈 값이 아닌지 확인
// 입력: id: 검사할 128-bit identity
// 출력: 한 byte 이상 0이 아니면 true
[[nodiscard]] inline bool isValidLocalMaskId(const LocalMaskId& id) noexcept
{
    return std::any_of(id.bytes.begin(), id.bytes.end(), [](std::uint8_t value) { return value != 0; });
}

// 목적: source-fixed geometry의 scalar parameter 범위를 검사
// 입력: geometry: normalized anchor와 선형/방사형 parameter
// 출력: finite이고 non-degenerate한 shape이면 true
[[nodiscard]] inline bool isValidLocalMaskGeometry(const LocalMaskGeometry& geometry) noexcept
{
    if (const auto* linear = std::get_if<LinearGradientMask>(&geometry))
    {
        return std::isfinite(linear->start.x) && std::isfinite(linear->start.y) && std::isfinite(linear->end.x) &&
               std::isfinite(linear->end.y) && linear->start != linear->end;
    }
    const auto& radial = std::get<RadialGradientMask>(geometry);
    return std::isfinite(radial.center.x) && std::isfinite(radial.center.y) && std::isfinite(radial.radiusX) &&
           std::isfinite(radial.radiusY) && radial.radiusX > 0.0 && radial.radiusY > 0.0 &&
           std::isfinite(radial.rotationRadians) && std::isfinite(radial.feather) && radial.feather >= 0.0 &&
           radial.feather <= 1.0;
}

// 목적: persisted mask basis가 완전한 fingerprint와 oriented full geometry를 보유하는지 검사
// 입력: basis: 검증된 source에서 capture한 metadata
// 출력: 저장 가능한 metadata와 SHA-256, 양수 geometry, EXIF orientation 범위면 true
[[nodiscard]] inline bool isValidLocalMaskSourceBasis(const LocalMaskSourceBasis& basis) noexcept
{
    return basis.sizeBytes >= 0 && basis.modifiedAtMs >= 0 && basis.sha256.has_value() && basis.width > 0 &&
           basis.height > 0 && basis.orientation >= 1 && basis.orientation <= 8;
}

}  // namespace flexraw::core::types
