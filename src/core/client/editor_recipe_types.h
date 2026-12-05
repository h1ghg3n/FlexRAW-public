#pragma once

#include <cstdint>
#include <optional>
#include <vector>

#include "client_identity.h"
#include "editor_content_revision.h"
#include "local_mask.h"
#include "pixel_geometry.h"
#include "right_angle_rotation.h"

namespace flexraw::core::client
{

// ID는 owner가 발급하는 process-local token이며 0은 미발급을 뜻합니다.
// Source-fixed basis는 orientation 후/user rotation 전, canonical은 user rotation 후/crop 전입니다.
struct EditorMaskProjection
{
    std::uint64_t projectionId{0};
    // 최신 accepted Final frame 참조이며 geometry/session validity에는 사용하지 않습니다.
    PreviewRequestId latestAcceptedFrameRequestId;
    types::LocalMaskSourceBasis sourceBasis;
    types::RightAngleRotation userRotation{types::RightAngleRotation::None};
    types::PixelSize canonicalFullGeometry;
    types::PixelRect committedCropRegion;
    types::PixelRect latestAcceptedFrameRegion;
    // Canonical projected geometry 전용 목록입니다. 저장용 source-fixed document가 아닙니다.
    std::vector<types::LocalExposureMask> projectedMasks;

    bool operator==(const EditorMaskProjection&) const = default;
};

struct LocalMaskDraftSnapshot
{
    std::uint64_t sessionId{0};
    std::uint64_t draftRevision{0};
    EditorContentRevision baseContentRevision;
    std::uint64_t projectionId{0};
    types::LocalExposureMask projectedMask;
    bool creating{false};
    bool invalidated{false};

    bool operator==(const LocalMaskDraftSnapshot&) const = default;
};

enum class NewLocalMaskKind : std::uint8_t
{
    LinearGradient,
    RadialGradient,
};

struct EditorRecipeCommandTarget
{
    ClientPhotoId photoId;
    EditorContentRevision expectedContentRevision;
};

struct BeginLocalMaskEditCommand
{
    EditorRecipeCommandTarget target;
    std::uint64_t projectionId{0};
    // Existing ID이면 kind를 사용하지 않습니다. 새 ID는 Runtime이 발급합니다.
    std::optional<types::LocalMaskId> maskId;
    NewLocalMaskKind kind{NewLocalMaskKind::LinearGradient};
};

struct UpdateLocalMaskDraftCommand
{
    std::uint64_t sessionId{0};
    std::uint64_t expectedDraftRevision{0};
    std::uint64_t projectionId{0};
    std::optional<types::LocalMaskGeometry> geometry;
    std::optional<float> exposureEv;
};

struct CommitLocalMaskEditCommand
{
    std::uint64_t sessionId{0};
    EditorContentRevision expectedContentRevision;
    std::uint64_t expectedDraftRevision{0};
    std::uint64_t projectionId{0};
};

struct SetLocalMaskEnabledCommand
{
    EditorRecipeCommandTarget target;
    types::LocalMaskId maskId;
    bool enabled{true};
};

struct RemoveLocalMaskCommand
{
    EditorRecipeCommandTarget target;
    types::LocalMaskId maskId;
};

struct ReorderLocalMasksCommand
{
    EditorRecipeCommandTarget target;
    std::vector<types::LocalMaskId> order;
};

}  // namespace flexraw::core::client
