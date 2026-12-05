#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>

#include "client_error.h"
#include "client_identity.h"
#include "client_result.h"
#include "display_frame.h"
#include "editor_client.h"
#include "preview_frame_context.h"
#include "preview_hard_clipping_map.h"

namespace flexraw::core::client
{

struct PreviewViewport
{
    std::uint32_t width{0};
    std::uint32_t height{0};

    bool operator==(const PreviewViewport&) const = default;
};

struct PreviewSourceGeometry
{
    std::uint32_t width{0};
    std::uint32_t height{0};

    bool operator==(const PreviewSourceGeometry&) const = default;
};

struct PreviewSourceRegion
{
    std::uint32_t x{0};
    std::uint32_t y{0};
    std::uint32_t width{0};
    std::uint32_t height{0};

    bool operator==(const PreviewSourceRegion&) const = default;
};

struct SetPreviewViewportCommand
{
    PreviewViewport viewport;
};

struct SetPreviewComparisonCommand
{
    // 기본 Develop recipe와 현재 보정 Preview의 비교를 요청하거나 해제한다.
    bool enabled{false};
};

struct SetPreviewCropEditingCommand
{
    // 현재 Develop 보정은 유지하고 committed crop만 우회한 편집 source를 요청하거나 해제한다.
    bool enabled{false};
};

struct SetPreviewEditableSourceCommand
{
    // 독립 consumer의 enable choice입니다. Legacy Crop enable 상태를 바꾸지 않습니다.
    bool enabled{false};
};

struct SetPreviewDetailCommand
{
    // 현재 Final frame의 source pixel 좌표계에서 bounded detail을 요청하거나 해제한다.
    bool enabled{false};
    PreviewRequestId sourceFrameRequestId;
    PreviewSourceRegion region;
    // Present이면 region은 parent-local이며 stale/invalid exact를 legacy로 fallback하지 않습니다.
    // sourceFrameRequestId는 0 또는 같은 parent ID만 허용합니다.
    std::optional<PreviewExactDetailParent> exactParent;
};

enum class PreviewFrameTier : std::uint8_t
{
    Thumbnail,
    Standard,
};

enum class PreviewPresentationMode : std::uint8_t
{
    Interactive,
    Final,
};

using PreviewHistogramBins = std::array<std::uint32_t, 256>;

struct PreviewHistogramSnapshot
{
    PreviewHistogramBins red{};
    PreviewHistogramBins green{};
    PreviewHistogramBins blue{};
    PreviewHistogramBins luminance{};
    std::uint64_t pixelCount{0};

    bool operator==(const PreviewHistogramSnapshot&) const = default;
};

struct PreviewClippingSnapshot
{
    std::uint64_t shadowPixelCount{0};
    std::uint64_t highlightPixelCount{0};
    std::uint64_t pixelCount{0};
    std::uint64_t nearShadowPixelCount{0};
    std::uint64_t nearHighlightPixelCount{0};

    bool operator==(const PreviewClippingSnapshot&) const = default;
};

struct PreviewAnalysisSnapshot
{
    PreviewHistogramSnapshot histogram;
    PreviewClippingSnapshot clipping;
    std::optional<PreviewHardClippingMap> hardClippingMap;

    bool operator==(const PreviewAnalysisSnapshot&) const = default;
};

struct PreviewFrameSnapshot
{
    // capturedContext가 있으면 legacy ID/photo/revision/sequence도 같은 값을 나타냅니다.
    PreviewRequestId requestId;
    ClientPhotoId photoId;
    SessionDevelopRevision developRevision;
    PreviewSequence previewSequence;
    PreviewFrameTier tier{PreviewFrameTier::Thumbnail};
    PreviewPresentationMode mode{PreviewPresentationMode::Final};
    DisplayFrame frame;
    std::optional<PreviewAnalysisSnapshot> analysis;
    // 현재 recipe의 source orientation, user rotation과 committed crop을 반영한 full pixel geometry.
    std::optional<PreviewSourceGeometry> sourceGeometry;
    std::optional<PreviewCapturedContext> capturedContext;
    std::optional<PreviewFrameProjection> frameProjection;
};

struct PreviewComparisonFrameSnapshot
{
    PreviewRequestId requestId;
    ClientPhotoId photoId;
    // 기본 recipe의 revision이 아니라 요청 당시 Editor의 session revision이다.
    SessionDevelopRevision capturedDevelopRevision;
    PreviewFrameTier tier{PreviewFrameTier::Thumbnail};
    DisplayFrame frame;
    std::optional<PreviewCapturedContext> capturedContext;
    std::optional<PreviewFrameProjection> frameProjection;
};

struct PreviewComparisonSnapshot
{
    bool enabled{false};
    // 일반 Preview의 activeRequestId와 독립적인 비교 요청이다.
    std::optional<PreviewRequestId> activeRequestId;
    std::optional<PreviewComparisonFrameSnapshot> baselineFrame;
    std::optional<PreviewCapturedContext> activeCapturedContext;
};

struct PreviewCropEditingFrameSnapshot
{
    PreviewRequestId requestId;
    ClientPhotoId photoId;
    SessionDevelopRevision capturedDevelopRevision;
    PreviewSequence capturedPreviewSequence;
    PreviewFrameTier tier{PreviewFrameTier::Thumbnail};
    DisplayFrame frame;
    std::optional<PreviewCapturedContext> capturedContext;
    std::optional<PreviewFrameProjection> frameProjection;
};

struct PreviewCropEditingSnapshot
{
    bool enabled{false};
    std::optional<PreviewRequestId> activeRequestId;
    std::optional<PreviewCropEditingFrameSnapshot> fullFrame;
    std::optional<PreviewCapturedContext> activeCapturedContext;
};

struct PreviewDetailFrameSnapshot
{
    PreviewRequestId requestId;
    PreviewRequestId sourceFrameRequestId;
    ClientPhotoId photoId;
    SessionDevelopRevision capturedDevelopRevision;
    PreviewSequence capturedPreviewSequence;
    // exactParent가 있으면 parent-local, 없으면 기존 Normal crop-local입니다.
    // Absolute canonical subregion은 frameProjection.canonicalRegion입니다.
    PreviewSourceRegion region;
    DisplayFrame frame;
    std::optional<PreviewCapturedContext> capturedContext;
    std::optional<PreviewFrameProjection> frameProjection;
    std::optional<PreviewExactDetailParent> exactParent;
};

struct PreviewDetailSnapshot
{
    bool enabled{false};
    std::optional<PreviewRequestId> activeRequestId;
    std::optional<PreviewDetailFrameSnapshot> frame;
    std::optional<PreviewCapturedContext> activeCapturedContext;
};

struct PreviewEditableSourceFrameSnapshot
{
    PreviewCapturedContext capturedContext;
    DisplayFrame frame;
    std::optional<PreviewFrameProjection> frameProjection;
};

struct PreviewEditableSourceSnapshot
{
    // 이 port의 consumer 상태이며 legacy cropEditing.enabled와 독립입니다.
    bool enabled{false};
    std::optional<PreviewRequestId> activeRequestId;
    std::optional<PreviewEditableSourceFrameSnapshot> frame;
    std::optional<PreviewCapturedContext> activeCapturedContext;
};

struct PreviewEditableSourceCommandState
{
    bool enabled{false};
    std::optional<PreviewRequestId> activeRequestId;
    std::optional<PreviewCapturedContext> activeCapturedContext;

    bool operator==(const PreviewEditableSourceCommandState&) const = default;
};

struct PreviewComparisonCommandState
{
    bool enabled{false};
    std::optional<PreviewRequestId> activeRequestId;
    std::optional<PreviewCapturedContext> activeCapturedContext;

    bool operator==(const PreviewComparisonCommandState&) const = default;
};

struct PreviewCropEditingCommandState
{
    bool enabled{false};
    std::optional<PreviewRequestId> activeRequestId;
    std::optional<PreviewCapturedContext> activeCapturedContext;

    bool operator==(const PreviewCropEditingCommandState&) const = default;
};

struct PreviewDetailCommandState
{
    bool enabled{false};
    std::optional<PreviewRequestId> activeRequestId;
    std::optional<PreviewRequestId> sourceFrameRequestId;
    std::optional<PreviewSourceRegion> region;
    std::optional<PreviewExactDetailParent> exactParent;
    std::optional<PreviewCapturedContext> activeCapturedContext;

    bool operator==(const PreviewDetailCommandState&) const = default;
};

struct PreviewPresentationSnapshot
{
    std::optional<PreviewViewport> viewport;
    std::optional<ClientPhotoId> selectedPhotoId;
    SessionDevelopRevision developRevision;
    PreviewSequence previewSequence;
    std::optional<PreviewRequestId> activeRequestId;
    std::optional<PreviewFrameSnapshot> currentFrame;
    PreviewComparisonSnapshot comparison;
    PreviewCropEditingSnapshot cropEditing;
    PreviewDetailSnapshot detail;
    // Legacy provider에서는 absent입니다. Present이면 developRevision과 같은 develop component입니다.
    std::optional<EditorContentRevision> contentRevision;
    std::optional<PreviewDraftIdentity> draftIdentity;
    PreviewSourceBindingToken sourceBindingToken;
    std::optional<PreviewCapturedContext> activeCapturedContext;
    PreviewEditableSourceSnapshot editableSource;
};

struct PreviewWarning
{
    std::optional<PreviewRequestId> requestId;
    std::optional<ClientPhotoId> photoId;
    SessionDevelopRevision developRevision;
    PreviewSequence previewSequence;
    ClientError error;
    std::optional<PreviewCapturedContext> capturedContext;

    bool operator==(const PreviewWarning&) const = default;
};

enum class PreviewTerminalState : std::uint8_t
{
    Completed,
    Failed,
    Cancelled,
};

struct PreviewTerminal
{
    std::optional<PreviewRequestId> requestId;
    std::optional<ClientPhotoId> photoId;
    SessionDevelopRevision developRevision;
    PreviewSequence previewSequence;
    PreviewTerminalState state{PreviewTerminalState::Completed};
    std::optional<ClientError> error;
    std::optional<PreviewCapturedContext> capturedContext;

    bool operator==(const PreviewTerminal&) const = default;
};

struct PreviewComparisonTransition
{
    // 비교 상태 변경이나 frame 폐기는 이 값의 존재로 구별한다.
    bool requestStarted{false};
    bool frameUpdated{false};
    // 비교 warning/terminal의 revision과 sequence는 요청 당시 캡처한 값이다.
    std::optional<PreviewWarning> warning;
    std::optional<PreviewTerminal> terminal;
};

struct PreviewCropEditingTransition
{
    bool requestStarted{false};
    bool frameUpdated{false};
    std::optional<PreviewWarning> warning;
    std::optional<PreviewTerminal> terminal;
};

struct PreviewDetailTransition
{
    bool requestStarted{false};
    bool frameUpdated{false};
    std::optional<PreviewWarning> warning;
    std::optional<PreviewTerminal> terminal;
};

struct PreviewEditableSourceTransition
{
    bool requestStarted{false};
    bool frameUpdated{false};
    std::optional<PreviewWarning> warning;
    std::optional<PreviewTerminal> terminal;
};

struct PreviewPresentationEventSequence
{
    std::uint64_t value{0};

    bool operator==(const PreviewPresentationEventSequence&) const = default;
};

struct PreviewPresentationEvent
{
    PreviewPresentationEventSequence sequence;
    bool initial{false};
    PreviewPresentationSnapshot snapshot;
    bool requestStarted{false};
    bool frameUpdated{false};
    std::optional<PreviewWarning> warning;
    std::optional<PreviewTerminal> terminal;
    // 일반 Preview lifecycle과 구별되는 기본 Develop 비교 transition.
    std::optional<PreviewComparisonTransition> comparison;
    // committed crop을 우회한 geometry 편집 source lifecycle.
    std::optional<PreviewCropEditingTransition> cropEditing;
    // 현재 Final frame identity에 묶인 bounded source-detail lifecycle.
    std::optional<PreviewDetailTransition> detail;
    std::optional<PreviewEditableSourceTransition> editableSource;
};

using PreviewViewportResult = ClientResult<PreviewViewport, ClientError>;
using PreviewRequestCancelResult = ClientResult<PreviewRequestId, ClientError>;
using PreviewComparisonResult = ClientResult<PreviewComparisonCommandState, ClientError>;
using PreviewCropEditingResult = ClientResult<PreviewCropEditingCommandState, ClientError>;
using PreviewDetailResult = ClientResult<PreviewDetailCommandState, ClientError>;
using PreviewEditableSourceResult = ClientResult<PreviewEditableSourceCommandState, ClientError>;
using PreviewPresentationCallback = std::function<void(const PreviewPresentationEvent&)>;

class IPreviewPresentationSubscription
{
public:
    // 목적: implementation별 Preview presentation subscription resource를 concrete destructor로 정리
    // 입력: 없음
    // 출력: 없음
    virtual ~IPreviewPresentationSubscription() = default;

    // 목적: queued event와 이후 Preview presentation callback 전달 차단
    // 입력: 없음
    // 출력: 없음; 여러 번 호출해도 같은 inactive 상태 유지
    virtual void unsubscribe() noexcept = 0;

    // 목적: subscription이 이후 callback을 받을 수 있는지 조회
    // 입력: 없음
    // 출력: callback 전달이 허용된 상태이면 true
    [[nodiscard]] virtual bool isActive() const noexcept = 0;
};

using PreviewPresentationSubscriptionHandle = std::shared_ptr<IPreviewPresentationSubscription>;
using PreviewPresentationSubscriptionResult = ClientResult<PreviewPresentationSubscriptionHandle, ClientError>;

class IPreviewPresentationClient
{
public:
    // 목적: implementation별 Preview presentation command resource를 concrete destructor로 정리
    // 입력: 없음
    // 출력: 없음
    virtual ~IPreviewPresentationClient() = default;

    // 목적: frontend viewport를 Preview owner의 최신 render target으로 설정
    // 입력: command: 양수 pixel width와 height
    // 출력: 적용된 viewport 또는 validation 오류
    [[nodiscard]] virtual PreviewViewportResult setPreviewViewport(const SetPreviewViewportCommand& command) = 0;

    // 목적: 현재 accepted Preview request의 향후 frame publication과 processing 취소
    // 입력: requestId: owner가 발급해 presentation snapshot에 공개한 identity
    // 출력: 취소된 identity 또는 stale·validation 오류
    [[nodiscard]] virtual PreviewRequestCancelResult cancelPreviewRequest(PreviewRequestId requestId) = 0;
};

class IPreviewComparisonClient
{
public:
    // 목적: 별도 비교 command port의 concrete implementation을 안전하게 소멸
    // 입력: 없음
    // 출력: 없음
    virtual ~IPreviewComparisonClient() = default;

    // 목적: 현재 선택 사진의 기본 Develop 비교를 시작하거나 현재 비교를 해제
    // 입력: command: 활성화 여부; 표시 mode와 분할 위치는 frontend가 소유
    // 출력: 적용된 활성 상태와 accepted request ID 또는 선택·source·viewport·submit 오류
    [[nodiscard]] virtual PreviewComparisonResult setPreviewComparison(const SetPreviewComparisonCommand& command) = 0;
};

class IPreviewCropEditingClient
{
public:
    // 목적: crop-edit Preview command port의 concrete implementation을 안전하게 소멸
    // 입력: 없음
    // 출력: 없음
    virtual ~IPreviewCropEditingClient() = default;

    // 목적: 현재 보정값의 full-frame crop 편집 source를 시작하거나 해제
    // 입력: command: 활성화 여부; overlay와 transient crop은 frontend가 소유
    // 출력: 적용된 상태와 accepted request ID 또는 선택·source·viewport·submit 오류
    [[nodiscard]] virtual PreviewCropEditingResult setPreviewCropEditing(
        const SetPreviewCropEditingCommand& command) = 0;
};

class IPreviewEditableSourceClient
{
public:
    // 목적: independent editable-source client의 concrete resource 정리
    // 입력: 없음
    // 출력: 없음
    virtual ~IPreviewEditableSourceClient() = default;

    // 목적: Crop과 같은 owner의 uncropped source를 독립 consumer로 요청
    // 입력: enable choice; legacy Crop UI enable은 바꾸지 않음
    // 출력: captured active context 또는 선택/source/viewport 오류
    [[nodiscard]] virtual PreviewEditableSourceResult setPreviewEditableSource(
        const SetPreviewEditableSourceCommand& command) = 0;
};

class IPreviewDetailClient
{
public:
    // 목적: bounded source-detail command port의 concrete implementation을 안전하게 소멸
    // 입력: 없음
    // 출력: 없음
    virtual ~IPreviewDetailClient() = default;

    // 목적: 현재 Final Preview identity에 묶인 source pixel detail을 시작하거나 해제
    // 입력: command: source frame identity와 crop-local bounded pixel region
    // 출력: 적용된 상태와 accepted request ID 또는 stale·validation 오류
    [[nodiscard]] virtual PreviewDetailResult setPreviewDetail(const SetPreviewDetailCommand& command) = 0;
};

class IPreviewPresentationEventSource
{
public:
    // 목적: implementation별 Preview presentation event resource를 concrete destructor로 정리
    // 입력: 없음
    // 출력: 없음
    virtual ~IPreviewPresentationEventSource() = default;

    // 목적: adapter delivery context에서 initial snapshot과 이후 frame·warning·terminal 구독
    // 입력: callback: immutable Preview presentation event consumer
    // 출력: unsubscribe lifetime handle 또는 callback·delivery context 오류
    [[nodiscard]] virtual PreviewPresentationSubscriptionResult subscribeToPreviewPresentation(
        PreviewPresentationCallback callback) = 0;
};

}  // namespace flexraw::core::client
