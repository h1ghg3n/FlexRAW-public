#pragma once

#include <cstdint>
#include <optional>

#include "client_identity.h"
#include "editor_content_revision.h"
#include "pixel_geometry.h"

namespace flexraw::core::client
{

struct PreviewSequence
{
    std::uint64_t value{0};

    bool operator==(const PreviewSequence&) const = default;
};

struct PreviewSourceBindingToken
{
    std::uint64_t value{0};

    bool operator==(const PreviewSourceBindingToken&) const = default;
};

enum class PreviewFrameRole : std::uint8_t
{
    Normal,
    Before,
    EditableTool,
    Detail,
};

struct PreviewDraftIdentity
{
    std::uint64_t sessionId{0};
    std::uint64_t draftRevision{0};

    bool operator==(const PreviewDraftIdentity&) const = default;
};

// Before도 요청 당시 Editor content를 캡처합니다. 실제 렌더 recipe의 digest가 아닙니다.
struct PreviewCapturedContext
{
    PreviewRequestId requestId;
    ClientPhotoId photoId;
    PreviewSourceBindingToken sourceBindingToken;
    EditorContentRevision contentRevision;
    std::optional<PreviewDraftIdentity> draftIdentity;
    PreviewFrameRole role{PreviewFrameRole::Normal};
    PreviewSequence previewSequence;

    bool operator==(const PreviewCapturedContext&) const = default;
};

// Post-orientation/post-user-rotation/pre-crop canonical pixel edges입니다.
// Raster sample center와 border/halo 의미는 exact Preview sampling 계약을 따릅니다.
struct PreviewFrameProjection
{
    std::uint64_t projectionId{0};
    types::PixelSize canonicalFullGeometry;
    types::PixelRect canonicalRegion;

    bool operator==(const PreviewFrameProjection&) const = default;
};

struct PreviewExactDetailParent
{
    PreviewCapturedContext context;
    PreviewFrameProjection projection;

    bool operator==(const PreviewExactDetailParent&) const = default;
};

// 목적: 알려진 Preview stream role인지 확인
// 입력: enum value
// 출력: 네 concrete role 범위이면 true
[[nodiscard]] constexpr bool isValidPreviewFrameRole(PreviewFrameRole role) noexcept
{
    return role == PreviewFrameRole::Normal || role == PreviewFrameRole::Before ||
           role == PreviewFrameRole::EditableTool || role == PreviewFrameRole::Detail;
}

// 목적: canonical projection의 ID와 overflow 없는 region bounds 검증
// 입력: owner가 발급한 projection
// 출력: 양수 full geometry 안의 nonempty region이면 true
[[nodiscard]] constexpr bool isValidPreviewFrameProjection(const PreviewFrameProjection& projection) noexcept
{
    const auto& full = projection.canonicalFullGeometry;
    const auto& region = projection.canonicalRegion;
    return projection.projectionId != 0 && full.width > 0 && full.height > 0 && region.width > 0 && region.height > 0 &&
           region.x < full.width && region.y < full.height && region.width <= full.width - region.x &&
           region.height <= full.height - region.y;
}

// 목적: exact detail parent가 검증된 Normal/EditableTool Final context를 표현하는지 검사
// 입력: accepted Final의 context와 projection
// 출력: parent shape가 유효하면 true; 실제 accepted Final 여부와 최신성은 owner가 검증
[[nodiscard]] constexpr bool isValidPreviewExactDetailParent(const PreviewExactDetailParent& parent) noexcept
{
    const auto& context = parent.context;
    return (context.role == PreviewFrameRole::Normal || context.role == PreviewFrameRole::EditableTool) &&
           context.requestId.value != 0 && context.photoId.value > 0 && context.sourceBindingToken.value != 0 &&
           (!context.draftIdentity || context.draftIdentity->sessionId != 0) &&
           isValidPreviewFrameProjection(parent.projection);
}

}  // namespace flexraw::core::client
