#pragma once

#include <optional>

#include <QImage>
#include <QMetaType>
#include <QSize>
#include <QString>

#include "clipping.h"
#include "develop_params.h"
#include "editor_recipe_types.h"
#include "error.h"
#include "file_types.h"
#include "histogram.h"
#include "operation_types.h"
#include "photo_identity.h"
#include "preview_frame_context.h"
#include "result.h"
#include "right_angle_rotation.h"
#include "source_read_binding.h"

namespace flexraw::core::orchestration
{

enum class PreviewTier
{
    Thumbnail,
    Standard,
};

enum class PreviewProgression
{
    Progressive,
    FinalOnly,
};

enum class PreviewRenderMode
{
    Interactive,
    Final,
};

struct PhotoSnapshot
{
    types::PhotoId photoId;
    QString transientKey;
    types::DevelopRevision developRevision{0};
    types::DevelopRevision localMaskRevision{0};
    std::uint64_t maskEditSessionId{0};
    std::uint64_t maskDraftRevision{0};
};

struct PreviewOperationStats
{
    qint64 queueWaitMs{0};
    qint64 cacheReadMs{0};
    qint64 decodeMs{0};
    qint64 cacheWriteMs{0};
    qint64 developMs{0};
    qint64 analysisMs{0};
    qint64 totalMs{0};
    bool sourceCacheHit{false};
};

struct PreviewDetailRegion
{
    std::uint32_t x{0};
    std::uint32_t y{0};
    std::uint32_t width{0};
    std::uint32_t height{0};

    bool operator==(const PreviewDetailRegion&) const = default;
};

// Processing request의 read identity입니다. Token은 검증 결과나 persisted identity가 아닙니다.
struct PreviewSourceReadContext
{
    std::uint64_t bindingToken{0};
    QString sessionKey;
    QString sourcePath;
    std::optional<types::SourceReadBinding> binding;

    bool operator==(const PreviewSourceReadContext&) const = default;
};

struct PreviewRequest
{
    PhotoSnapshot photo;
    types::FileDescriptor source;
    QSize targetSize;
    types::DevelopParams params;
    types::PreviewSequence previewSequence{0};
    PreviewProgression progression{PreviewProgression::Progressive};
    PreviewRenderMode renderMode{PreviewRenderMode::Final};
    // committed crop 뒤의 source pixel 좌표계에서 요청된 bounded detail region.
    std::optional<PreviewDetailRegion> detailRegion;
    types::LocalMaskDocument localMasks;
    std::optional<PreviewSourceReadContext> sourceReadContext;
    client::PreviewFrameRole role{client::PreviewFrameRole::Normal};
    std::optional<client::PreviewExactDetailParent> exactParent;
    // Empty recipe도 same-read binding/grid가 필요한 Core-private 요청입니다. Legacy 성공으로 낮추지 않습니다.
    bool requireVerifiedRasterSource{false};
};

// Decode/geometry consumer가 제공하는 exact metadata입니다. Crop 비율이나 display 크기로 역산하지 않습니다.
struct PreviewEditableSourceGeometry
{
    types::PixelSize orientedFullGeometry;
    std::uint8_t sourceOrientation{1};
    types::RightAngleRotation userRotation{types::RightAngleRotation::None};
    types::PixelSize canonicalFullGeometry;
    types::PixelRect frameRegion;

    bool operator==(const PreviewEditableSourceGeometry&) const = default;
};

struct PreviewResult
{
    types::RequestId requestId{0};
    PhotoSnapshot photo;
    QString sourcePath;
    types::PreviewSequence previewSequence{0};
    PreviewTier tier{PreviewTier::Thumbnail};
    PreviewRenderMode renderMode{PreviewRenderMode::Final};
    QImage image;
    develop::ImageHistogram histogram;
    develop::ClippingSummary clipping;
    PreviewOperationStats stats;
    develop::HardClippingMap hardClippingMap;
    // source orientation, user rotation과 committed crop을 반영한 full pixel geometry.
    std::optional<QSize> sourceSize;
    std::optional<PreviewEditableSourceGeometry> editableSourceGeometry;
    std::optional<PreviewSourceReadContext> sourceReadContext;
    // 실제 source read/cache admission을 통과한 evidence이며 request의 기대값과 구별합니다.
    std::optional<types::SourceReadBinding> sourceBinding;
    std::optional<PreviewEditableSourceGeometry> samplingGeometry;
    std::optional<client::PreviewCapturedContext> capturedContext;
    std::optional<client::PreviewFrameProjection> frameProjection;
    std::optional<client::PreviewExactDetailParent> exactParent;
};

struct PreviewIssue
{
    types::RequestId requestId{0};
    PhotoSnapshot photo;
    QString sourcePath;
    types::PreviewSequence previewSequence{0};
    types::CoreError error;
    std::optional<client::PreviewCapturedContext> capturedContext;
};

using PreviewSubmissionResult = types::Result<types::RequestId, types::CoreError>;

}  // namespace flexraw::core::orchestration

Q_DECLARE_METATYPE(flexraw::core::orchestration::PreviewTier)
Q_DECLARE_METATYPE(flexraw::core::orchestration::PreviewProgression)
Q_DECLARE_METATYPE(flexraw::core::orchestration::PreviewRenderMode)
Q_DECLARE_METATYPE(flexraw::core::orchestration::PreviewResult)
Q_DECLARE_METATYPE(flexraw::core::orchestration::PreviewIssue)
