#include "qt_preview_presentation_event_adapter.h"

#include <algorithm>
#include <limits>
#include <mutex>
#include <utility>

#include <QMetaObject>
#include <QSize>
#include <QThread>

#include "client_error_projection.h"
#include "clipping.h"
#include "display_frame_qt_adapter.h"
#include "editor_orchestrator.h"
#include "histogram.h"
#include "preview_contracts.h"

namespace flexraw::ui::facade
{
namespace
{

// 목적: internal Preview tier를 frontend-neutral presentation tier로 변환
// 입력: tier: thumbnail 또는 standard pipeline 단계
// 출력: 같은 의미의 client enum
[[nodiscard]] core::client::PreviewFrameTier toClientTier(core::orchestration::PreviewTier tier) noexcept
{
    return tier == core::orchestration::PreviewTier::Standard ? core::client::PreviewFrameTier::Standard
                                                              : core::client::PreviewFrameTier::Thumbnail;
}

// 목적: internal Preview render mode를 frontend-neutral presentation mode로 변환
// 입력: mode: interactive 또는 final render 의미
// 출력: 같은 의미의 client enum
[[nodiscard]] core::client::PreviewPresentationMode toClientMode(core::orchestration::PreviewRenderMode mode) noexcept
{
    return mode == core::orchestration::PreviewRenderMode::Interactive
               ? core::client::PreviewPresentationMode::Interactive
               : core::client::PreviewPresentationMode::Final;
}

// 목적: Qt orchestration source 크기를 frontend-neutral full pixel geometry로 변환
// 입력: sourceSize: pipeline이 정확히 확인한 optional source 크기
// 출력: 양수 extent이면 client geometry, 아니면 빈 값
[[nodiscard]] std::optional<core::client::PreviewSourceGeometry> toClientSourceGeometry(
    const std::optional<QSize>& sourceSize)
{
    if (!sourceSize.has_value() || !sourceSize->isValid())
    {
        return std::nullopt;
    }
    return core::client::PreviewSourceGeometry{static_cast<std::uint32_t>(sourceSize->width()),
                                               static_cast<std::uint32_t>(sourceSize->height())};
}

// 목적: Qt histogram value를 fixed-width client snapshot으로 변환
// 입력: histogram: worker가 계산한 256-bin channel count
// 출력: ownership이 독립된 fixed-width histogram
[[nodiscard]] core::client::PreviewHistogramSnapshot toClientHistogram(const core::develop::ImageHistogram& histogram)
{
    core::client::PreviewHistogramSnapshot snapshot;
    std::copy(histogram.red.cbegin(), histogram.red.cend(), snapshot.red.begin());
    std::copy(histogram.green.cbegin(), histogram.green.cend(), snapshot.green.begin());
    std::copy(histogram.blue.cbegin(), histogram.blue.cend(), snapshot.blue.begin());
    std::copy(histogram.luminance.cbegin(), histogram.luminance.cend(), snapshot.luminance.begin());
    snapshot.pixelCount = histogram.pixelCount;
    return snapshot;
}

// 목적: Qt clipping value를 fixed-width client snapshot으로 변환
// 입력: clipping: hard·near shadow/highlight와 전체 pixel count
// 출력: 같은 count를 가진 client clipping snapshot
[[nodiscard]] core::client::PreviewClippingSnapshot toClientClipping(
    const core::develop::ClippingSummary& clipping) noexcept
{
    return {clipping.shadowPixelCount,
            clipping.highlightPixelCount,
            clipping.pixelCount,
            clipping.nearShadowPixelCount,
            clipping.nearHighlightPixelCount};
}

// 목적: internal hard clipping map을 DisplayFrame geometry에 맞는 checked client map으로 변환
// 입력: map: internal packed 위치 map, frameWidth/frameHeight: 현재 Final Preview 크기
// 출력: geometry와 packed data가 모두 유효한 immutable client map, 아니면 빈 값
[[nodiscard]] std::optional<core::client::PreviewHardClippingMap> toClientHardClippingMap(
    const core::develop::HardClippingMap& map, std::uint32_t frameWidth, std::uint32_t frameHeight)
{
    if (map.isEmpty() || map.width <= 0 || map.height <= 0 || static_cast<std::uint32_t>(map.width) != frameWidth ||
        static_cast<std::uint32_t>(map.height) != frameHeight)
    {
        return std::nullopt;
    }

    const std::span<const std::uint8_t> packed = map.packedData();
    return core::client::PreviewHardClippingMap::create(
        frameWidth, frameHeight, std::vector<std::uint8_t>(packed.begin(), packed.end()));
}

// 목적: internal Preview issue의 optional request identity를 client 값으로 변환
// 입력: requestId: accepted 전 failure이면 0
// 출력: nonzero request만 가진 optional identity
[[nodiscard]] std::optional<core::client::PreviewRequestId> toOptionalRequestId(std::uint64_t requestId)
{
    return requestId == 0 ? std::nullopt
                          : std::optional<core::client::PreviewRequestId>{core::client::PreviewRequestId{requestId}};
}

// 목적: internal photo identity의 optional client projection 생성
// 입력: photoId: 선택되지 않았으면 0
// 출력: 양수 PhotoId만 가진 optional identity
[[nodiscard]] std::optional<core::client::ClientPhotoId> toOptionalPhotoId(std::int64_t photoId)
{
    return photoId <= 0 ? std::nullopt
                        : std::optional<core::client::ClientPhotoId>{core::client::ClientPhotoId{photoId}};
}

}  // namespace

struct QtPreviewPresentationEventAdapter::SubscriptionState
{
    // 목적: queued event와 이후 callback 전달을 idempotent하게 차단
    // 입력: 없음
    // 출력: inactive state와 해제된 callback
    void unsubscribe() noexcept
    {
        const std::scoped_lock lock(mutex);
        active = false;
        callback = {};
    }

    // 목적: subscription callback 전달 가능 상태를 thread-safe하게 조회
    // 입력: 없음
    // 출력: active이면 true
    [[nodiscard]] bool isActive() const noexcept
    {
        const std::scoped_lock lock(mutex);
        return active;
    }

    mutable std::recursive_mutex mutex;
    bool active{true};
    core::client::PreviewPresentationCallback callback;
};

class QtPreviewPresentationEventAdapter::Subscription final : public core::client::IPreviewPresentationSubscription
{
public:
    // 목적: public handle과 shared subscription delivery state 연결
    // 입력: state: adapter queued callback과 공유할 lifetime state
    // 출력: active RAII subscription handle
    explicit Subscription(SubscriptionStatePtr state) : m_state(std::move(state)) {}

    // 목적: 마지막 handle 해제 시 queued event와 이후 callback 전달 차단
    // 입력: 없음
    // 출력: inactive subscription
    ~Subscription() override
    {
        unsubscribe();
    }

    // 목적: queued event와 이후 Preview presentation callback 전달을 idempotent하게 차단
    // 입력: 없음
    // 출력: 없음
    void unsubscribe() noexcept override
    {
        m_state->unsubscribe();
    }

    // 목적: subscription이 이후 callback을 받을 수 있는지 조회
    // 입력: 없음
    // 출력: callback 전달이 허용된 상태이면 true
    [[nodiscard]] bool isActive() const noexcept override
    {
        return m_state->isActive();
    }

private:
    SubscriptionStatePtr m_state;
};

// 목적: Qt-free histogram snapshot을 기존 Qt Develop panel 값으로 변환
// 입력: snapshot: fixed-width 256-bin RGB/luminance 분석
// 출력: 같은 channel count를 보존한 develop histogram
core::develop::ImageHistogram toDevelopHistogram(const core::client::PreviewHistogramSnapshot& snapshot)
{
    core::develop::ImageHistogram histogram;
    std::copy(snapshot.red.cbegin(), snapshot.red.cend(), histogram.red.begin());
    std::copy(snapshot.green.cbegin(), snapshot.green.cend(), histogram.green.begin());
    std::copy(snapshot.blue.cbegin(), snapshot.blue.cend(), histogram.blue.begin());
    std::copy(snapshot.luminance.cbegin(), snapshot.luminance.cend(), histogram.luminance.begin());
    histogram.pixelCount = snapshot.pixelCount;
    return histogram;
}

// 목적: Qt-free clipping snapshot을 기존 Qt Preview widget 값으로 변환
// 입력: snapshot: hard·near shadow/highlight와 전체 pixel count
// 출력: 같은 count를 보존한 develop clipping summary
core::develop::ClippingSummary toDevelopClipping(const core::client::PreviewClippingSnapshot& snapshot)
{
    return {snapshot.shadowPixelCount,
            snapshot.highlightPixelCount,
            snapshot.pixelCount,
            snapshot.nearShadowPixelCount,
            snapshot.nearHighlightPixelCount};
}

// 목적: Editor Preview lifecycle을 Qt-free presentation snapshot/event로 변환
// 입력: editorOrchestrator: authoritative Preview request owner, parent: Qt lifetime owner
// 출력: 현재 Qt delivery context에 bound된 adapter
QtPreviewPresentationEventAdapter::QtPreviewPresentationEventAdapter(
    core::orchestration::EditorOrchestrator& editorOrchestrator, QObject* parent)
    : QObject(parent), m_editorOrchestrator(&editorOrchestrator)
{
    Q_ASSERT(m_editorOrchestrator->thread() == thread());
    synchronizeOwnerState();
    connectComparisonSignals();
    connectCropEditingSignals();
    connectDetailSignals();
    using Owner = core::orchestration::EditorOrchestrator;
    connect(m_editorOrchestrator,
            &Owner::previewPresentationStateChanged,
            this,
            &QtPreviewPresentationEventAdapter::recordOwnerStateChanged,
            Qt::DirectConnection);
    connect(m_editorOrchestrator,
            &Owner::previewUpdated,
            this,
            &QtPreviewPresentationEventAdapter::recordFrame,
            Qt::DirectConnection);
    connect(m_editorOrchestrator,
            &Owner::previewCapturedStarted,
            this,
            &QtPreviewPresentationEventAdapter::recordCapturedStarted,
            Qt::DirectConnection);
    connect(m_editorOrchestrator,
            &Owner::previewCapturedWarning,
            this,
            &QtPreviewPresentationEventAdapter::recordCapturedWarning,
            Qt::DirectConnection);
    connect(m_editorOrchestrator,
            &Owner::previewCapturedTerminal,
            this,
            &QtPreviewPresentationEventAdapter::recordCapturedTerminal,
            Qt::DirectConnection);
    initializeActiveContexts();
}

// 목적: Core owner의 별도 비교 lifecycle signal을 delivery adapter에 연결
// 입력: 없음
// 출력: 동일 Qt thread의 direct signal 연결
void QtPreviewPresentationEventAdapter::connectComparisonSignals()
{
    using Owner = core::orchestration::EditorOrchestrator;
    connect(m_editorOrchestrator,
            &Owner::previewComparisonStateChanged,
            this,
            &QtPreviewPresentationEventAdapter::recordComparisonStateChanged,
            Qt::DirectConnection);
    connect(m_editorOrchestrator,
            &Owner::previewComparisonUpdated,
            this,
            &QtPreviewPresentationEventAdapter::recordComparisonFrame,
            Qt::DirectConnection);
}

// 목적: Core owner의 crop 편집 source lifecycle signal을 delivery adapter에 연결
// 입력: 없음
// 출력: 동일 Qt thread의 direct signal 연결
void QtPreviewPresentationEventAdapter::connectCropEditingSignals()
{
    using Owner = core::orchestration::EditorOrchestrator;
    connect(m_editorOrchestrator,
            &Owner::previewCropEditingStateChanged,
            this,
            &QtPreviewPresentationEventAdapter::recordCropEditingStateChanged,
            Qt::DirectConnection);
    connect(m_editorOrchestrator,
            &Owner::previewEditableSourceStateChanged,
            this,
            &QtPreviewPresentationEventAdapter::recordCropEditingStateChanged,
            Qt::DirectConnection);
    connect(m_editorOrchestrator,
            &Owner::previewEditableSourceUpdated,
            this,
            &QtPreviewPresentationEventAdapter::recordCropEditingFrame,
            Qt::DirectConnection);
}

// 목적: Core owner의 bounded source-detail lifecycle signal을 delivery adapter에 연결
// 입력: 없음
// 출력: 동일 Qt thread의 direct signal 연결
void QtPreviewPresentationEventAdapter::connectDetailSignals()
{
    using Owner = core::orchestration::EditorOrchestrator;
    connect(m_editorOrchestrator,
            &Owner::previewDetailStateChanged,
            this,
            &QtPreviewPresentationEventAdapter::recordDetailStateChanged,
            Qt::DirectConnection);
    connect(m_editorOrchestrator,
            &Owner::previewDetailUpdated,
            this,
            &QtPreviewPresentationEventAdapter::recordDetailFrame,
            Qt::DirectConnection);
}

// 목적: queued callback을 차단하고 outliving subscription handle을 inactive 상태로 전환
// 입력: 없음
// 출력: adapter destruction 이후 callback 없음
QtPreviewPresentationEventAdapter::~QtPreviewPresentationEventAdapter()
{
    m_shuttingDown = true;
    for (const std::weak_ptr<SubscriptionState>& weakState : m_subscriptions)
    {
        if (const SubscriptionStatePtr state = weakState.lock(); state != nullptr)
        {
            state->unsubscribe();
        }
    }
    m_subscriptions.clear();
}

// 목적: adapter delivery context에서 initial snapshot과 이후 frame·warning·terminal 구독
// 입력: callback: immutable Preview presentation event consumer
// 출력: RAII unsubscribe handle 또는 callback·thread 오류
core::client::PreviewPresentationSubscriptionResult QtPreviewPresentationEventAdapter::subscribeToPreviewPresentation(
    core::client::PreviewPresentationCallback callback)
{
    if (!callback)
    {
        return core::client::PreviewPresentationSubscriptionResult::failure(
            {core::client::ClientErrorCode::InvalidArgument, "Preview presentation callback must not be empty."});
    }
    if (QThread::currentThread() != thread())
    {
        return core::client::PreviewPresentationSubscriptionResult::failure(
            {core::client::ClientErrorCode::Conflict,
             "Preview presentation subscription must be created on its adapter delivery context."});
    }
    if (m_shuttingDown)
    {
        return core::client::PreviewPresentationSubscriptionResult::failure(
            {core::client::ClientErrorCode::Conflict, "Preview presentation event adapter is shutting down."});
    }

    const SubscriptionStatePtr state = std::make_shared<SubscriptionState>();
    state->callback = std::move(callback);
    core::client::PreviewPresentationSubscriptionHandle handle = std::make_shared<Subscription>(state);
    std::erase_if(m_subscriptions, [](const std::weak_ptr<SubscriptionState>& weakState) {
        const SubscriptionStatePtr existingState = weakState.lock();
        return existingState == nullptr || !existingState->isActive();
    });
    m_subscriptions.emplace_back(state);
    core::client::PreviewPresentationEvent initialEvent{
        nextEventSequence(),
        true,
        m_snapshot,
        false,
        false,
        std::nullopt,
        std::nullopt,
    };
    if (!enqueueEvent(state, std::move(initialEvent)))
    {
        state->unsubscribe();
        return core::client::PreviewPresentationSubscriptionResult::failure(
            {core::client::ClientErrorCode::Unknown, "Unable to queue the initial Preview presentation event."});
    }
    return core::client::PreviewPresentationSubscriptionResult::success(std::move(handle));
}

// 목적: adapter lifetime에서 0을 사용하지 않는 단조 event sequence 발급
// 입력: 없음
// 출력: 다음 Preview presentation event sequence
core::client::PreviewPresentationEventSequence QtPreviewPresentationEventAdapter::nextEventSequence() noexcept
{
    const std::uint64_t value = m_nextEventSequence;
    m_nextEventSequence = value == std::numeric_limits<std::uint64_t>::max() ? 1 : value + 1;
    return {value};
}

// 목적: Editor owner의 viewport·selection·request state를 presentation snapshot에 동기화
// 입력: 없음
// 출력: photo·develop revision·preview sequence가 다른 frame을 제거한 최신 snapshot
void QtPreviewPresentationEventAdapter::synchronizeOwnerState()
{
    const auto editor = m_editorOrchestrator->editorSnapshot();
    m_snapshot.selectedPhotoId = editor.hasSelection ? std::optional{editor.photoId} : std::nullopt;
    m_snapshot.developRevision = editor.developRevision;
    m_snapshot.contentRevision = editor.contentRevision;
    m_snapshot.draftIdentity = editor.localMaskDraft && !editor.localMaskDraft->invalidated
                                   ? std::optional{core::client::PreviewDraftIdentity{
                                         editor.localMaskDraft->sessionId, editor.localMaskDraft->draftRevision}}
                                   : std::nullopt;
    m_snapshot.sourceBindingToken = m_editorOrchestrator->previewSourceBindingToken();
    m_snapshot.previewSequence = {m_editorOrchestrator->previewSequence()};
    m_snapshot.activeCapturedContext =
        m_editorOrchestrator->activePreviewContext(core::client::PreviewFrameRole::Normal);
    m_snapshot.activeRequestId =
        m_snapshot.activeCapturedContext ? std::optional{m_snapshot.activeCapturedContext->requestId} : std::nullopt;
    const QSize targetSize = m_editorOrchestrator->previewTargetSize();
    m_snapshot.viewport =
        targetSize.isValid()
            ? std::optional{core::client::PreviewViewport{static_cast<std::uint32_t>(targetSize.width()),
                                                          static_cast<std::uint32_t>(targetSize.height())}}
            : std::nullopt;
    if (m_snapshot.currentFrame && (!isCurrentContent(m_snapshot.currentFrame->capturedContext) ||
                                    m_snapshot.currentFrame->photoId != m_snapshot.selectedPhotoId ||
                                    m_snapshot.currentFrame->developRevision != m_snapshot.developRevision ||
                                    m_snapshot.currentFrame->previewSequence != m_snapshot.previewSequence))
    {
        m_snapshot.currentFrame.reset();
    }
    synchronizeComparisonState(targetSize);
    synchronizeCropEditingState(targetSize);
    synchronizeDetailState();
}

// 목적: 현재 사진·viewport와 Core 비교 상태에 맞춰 비교 frame을 보존 또는 폐기
// 입력: targetSize: owner의 최신 render viewport
// 출력: 비교 snapshot과 frame validity 동기화
void QtPreviewPresentationEventAdapter::synchronizeComparisonState(const QSize& targetSize)
{
    const core::client::PreviewComparisonCommandState owner = m_editorOrchestrator->previewComparisonState();
    m_snapshot.comparison.enabled = owner.enabled;
    m_snapshot.comparison.activeRequestId = owner.activeRequestId;
    m_snapshot.comparison.activeCapturedContext = owner.activeCapturedContext;
    const auto& frame = m_snapshot.comparison.baselineFrame;
    if (!owner.enabled || !m_snapshot.selectedPhotoId.has_value() ||
        (frame.has_value() &&
         (frame->photoId != *m_snapshot.selectedPhotoId ||
          (frame->capturedContext && frame->capturedContext->sourceBindingToken != m_snapshot.sourceBindingToken) ||
          m_comparisonViewport != std::optional<QSize>{targetSize})))
    {
        m_snapshot.comparison.baselineFrame.reset();
        m_comparisonViewport.reset();
    }
}

// 목적: 현재 사진·revision·viewport와 Core crop 편집 상태에 맞춰 full-frame source 보존 또는 폐기
// 입력: targetSize: owner의 최신 render viewport
// 출력: crop 편집 snapshot과 frame validity 동기화
void QtPreviewPresentationEventAdapter::synchronizeCropEditingState(const QSize&)
{
    const auto crop = m_editorOrchestrator->previewCropEditingState();
    const auto tool = m_editorOrchestrator->previewEditableSourceState();
    m_snapshot.cropEditing.enabled = crop.enabled;
    m_snapshot.cropEditing.activeRequestId = crop.activeRequestId;
    m_snapshot.cropEditing.activeCapturedContext = crop.activeCapturedContext;
    m_snapshot.editableSource.enabled = tool.enabled;
    m_snapshot.editableSource.activeRequestId = tool.activeRequestId;
    m_snapshot.editableSource.activeCapturedContext = tool.activeCapturedContext;
    if (m_activeCropEditing)
    {
        m_cropRequestConsumer =
            m_cropRequestConsumer || crop.activeCapturedContext == m_activeCropEditing->capturedContext;
        m_editableRequestConsumer =
            m_editableRequestConsumer || tool.activeCapturedContext == m_activeCropEditing->capturedContext;
    }
    if ((!crop.enabled && !tool.enabled) ||
        (m_editableBacking &&
         (!isCurrentContent(m_editableBacking->capturedContext) ||
          m_editorOrchestrator->acceptedPreviewContext(core::client::PreviewFrameRole::EditableTool) !=
              m_editableBacking->capturedContext)))
    {
        m_editableBacking.reset();
    }
    m_snapshot.cropEditing.fullFrame = crop.enabled ? m_editableBacking : std::nullopt;
    m_snapshot.editableSource.frame.reset();
    if (tool.enabled && m_editableBacking && m_editableBacking->capturedContext)
    {
        m_snapshot.editableSource.frame = core::client::PreviewEditableSourceFrameSnapshot{
            *m_editableBacking->capturedContext, m_editableBacking->frame, m_editableBacking->frameProjection};
    }
}

// 목적: 현재 사진·revision과 Core detail 상태에 맞춰 bounded frame 보존 또는 폐기
// 입력: 없음
// 출력: detail snapshot과 frame validity 동기화
void QtPreviewPresentationEventAdapter::synchronizeDetailState()
{
    const auto owner = m_editorOrchestrator->previewDetailState();
    m_snapshot.detail.enabled = owner.enabled;
    m_snapshot.detail.activeRequestId = owner.activeRequestId;
    m_snapshot.detail.activeCapturedContext = owner.activeCapturedContext;
    const auto& frame = m_snapshot.detail.frame;
    if (!frame)
    {
        return;
    }
    bool valid = owner.enabled && isCurrentContent(frame->capturedContext) &&
                 owner.sourceFrameRequestId == frame->sourceFrameRequestId && owner.region == frame->region &&
                 owner.exactParent == frame->exactParent;
    if (frame->exactParent)
    {
        valid = valid &&
                m_editorOrchestrator->previewExactDetailParent(frame->exactParent->context.role) == frame->exactParent;
    }
    if (!valid)
    {
        m_snapshot.detail.frame.reset();
    }
}

// 목적: owner state invalidation을 frame 없는 presentation event로 전달
// 입력: 없음
// 출력: 최신 snapshot event queue 등록
void QtPreviewPresentationEventAdapter::recordOwnerStateChanged()
{
    synchronizeOwnerState();
    publishEvent(false, false, std::nullopt, std::nullopt);
}

// 목적: stale filtering이 끝난 Qt Preview result를 client frame/analysis로 투영
// 입력: result: current request의 image, analysis와 identity
// 출력: currentFrame이 갱신된 event 또는 projection warning
void QtPreviewPresentationEventAdapter::recordFrame(const core::orchestration::PreviewResult& result)
{
    if (!acceptFrame(result, core::client::PreviewFrameRole::Normal))
    {
        return;
    }
    synchronizeOwnerState();
    const std::optional<core::client::DisplayFrame> displayFrame = toDisplayFrame(result.image, result.previewSequence);
    if (!displayFrame.has_value())
    {
        publishEvent(false,
                     false,
                     core::client::PreviewWarning{toOptionalRequestId(result.requestId),
                                                  toOptionalPhotoId(result.photo.photoId.value),
                                                  {result.photo.developRevision},
                                                  {result.previewSequence},
                                                  {core::client::ClientErrorCode::Unknown,
                                                   "Unable to project the current Preview image into DisplayFrame."},
                                                  result.capturedContext},
                     std::nullopt);
        return;
    }

    std::optional<core::client::PreviewAnalysisSnapshot> analysis;
    if (result.renderMode == core::orchestration::PreviewRenderMode::Final)
    {
        analysis = core::client::PreviewAnalysisSnapshot{
            toClientHistogram(result.histogram),
            toClientClipping(result.clipping),
            toClientHardClippingMap(result.hardClippingMap, displayFrame->width(), displayFrame->height())};
    }

    core::client::PreviewFrameSnapshot frame{
        {result.requestId},
        {result.photo.photoId.value},
        {result.photo.developRevision},
        {result.previewSequence},
        toClientTier(result.tier),
        toClientMode(result.renderMode),
        *displayFrame,
        std::move(analysis),
        toClientSourceGeometry(result.sourceSize),
        result.capturedContext,
        result.frameProjection,
    };
    m_snapshot.selectedPhotoId = frame.photoId;
    m_snapshot.developRevision = frame.developRevision;
    m_snapshot.previewSequence = frame.previewSequence;
    m_snapshot.currentFrame = std::move(frame);
    publishEvent(false, true, std::nullopt, std::nullopt);
}

// 목적: 비교 활성화 또는 무효화를 독립 transition으로 발행
// 입력: 없음
// 출력: 비교 상태가 반영된 event
void QtPreviewPresentationEventAdapter::recordComparisonStateChanged()
{
    synchronizeOwnerState();
    publishEvent(false, false, std::nullopt, std::nullopt, core::client::PreviewComparisonTransition{});
}

// 목적: 기본 Develop frame을 일반 Preview와 별도 snapshot에 투영
// 입력: result: owner가 검증한 비교 frame
// 출력: 비교 frame event 또는 projection warning
void QtPreviewPresentationEventAdapter::recordComparisonFrame(const core::orchestration::PreviewResult& result)
{
    if (!acceptFrame(result, core::client::PreviewFrameRole::Before))
    {
        return;
    }
    synchronizeOwnerState();
    if (!m_activeComparison.has_value() || m_activeComparison->requestId.value != result.requestId ||
        !m_snapshot.comparison.enabled || m_snapshot.selectedPhotoId != m_activeComparison->photoId)
    {
        return;
    }
    const std::optional<core::client::DisplayFrame> displayFrame = toDisplayFrame(result.image, result.previewSequence);
    core::client::PreviewComparisonTransition transition;
    if (!displayFrame.has_value())
    {
        transition.warning = core::client::PreviewWarning{
            m_activeComparison->requestId,
            m_activeComparison->photoId,
            m_activeComparison->developRevision,
            m_activeComparison->previewSequence,
            {core::client::ClientErrorCode::Unknown, "Unable to project the comparison Preview image."},
            result.capturedContext};
        publishEvent(false, false, std::nullopt, std::nullopt, transition);
        return;
    }
    m_comparisonViewport = m_editorOrchestrator->previewTargetSize();
    m_snapshot.comparison.baselineFrame = core::client::PreviewComparisonFrameSnapshot{{result.requestId},
                                                                                       {result.photo.photoId.value},
                                                                                       {result.photo.developRevision},
                                                                                       toClientTier(result.tier),
                                                                                       *displayFrame,
                                                                                       result.capturedContext,
                                                                                       result.frameProjection};
    transition.frameUpdated = true;
    publishEvent(false, false, std::nullopt, std::nullopt, transition);
}

// 목적: crop 편집 활성화 또는 무효화를 독립 transition으로 발행
// 입력: 없음
// 출력: crop 편집 상태가 반영된 event
void QtPreviewPresentationEventAdapter::recordCropEditingStateChanged()
{
    const bool cropEnabled = m_snapshot.cropEditing.enabled;
    const bool toolEnabled = m_snapshot.editableSource.enabled;
    synchronizeOwnerState();
    publishEvent(false,
                 false,
                 std::nullopt,
                 std::nullopt,
                 std::nullopt,
                 core::client::PreviewCropEditingTransition{
                     !cropEnabled && m_snapshot.cropEditing.activeCapturedContext.has_value(),
                     !cropEnabled && m_snapshot.cropEditing.fullFrame.has_value(),
                     std::nullopt,
                     std::nullopt},
                 std::nullopt,
                 core::client::PreviewEditableSourceTransition{
                     !toolEnabled && m_snapshot.editableSource.activeCapturedContext.has_value(),
                     !toolEnabled && m_snapshot.editableSource.frame.has_value(),
                     std::nullopt,
                     std::nullopt});
}

// 목적: current Develop과 full-frame crop을 가진 frame을 별도 snapshot에 투영
// 입력: result: owner가 검증한 crop 편집 frame
// 출력: full-frame event 또는 projection warning
void QtPreviewPresentationEventAdapter::recordCropEditingFrame(const core::orchestration::PreviewResult& result)
{
    if (!acceptFrame(result, core::client::PreviewFrameRole::EditableTool))
    {
        return;
    }
    synchronizeOwnerState();
    if (!m_activeCropEditing.has_value() || m_activeCropEditing->requestId.value != result.requestId ||
        (!m_snapshot.cropEditing.enabled && !m_snapshot.editableSource.enabled) ||
        m_snapshot.selectedPhotoId != m_activeCropEditing->photoId)
    {
        return;
    }
    const std::optional<core::client::DisplayFrame> displayFrame = toDisplayFrame(result.image, result.previewSequence);
    core::client::PreviewCropEditingTransition transition;
    if (!displayFrame.has_value())
    {
        transition.warning = core::client::PreviewWarning{
            m_activeCropEditing->requestId,
            m_activeCropEditing->photoId,
            m_activeCropEditing->developRevision,
            m_activeCropEditing->previewSequence,
            {core::client::ClientErrorCode::Unknown, "Unable to project the crop editing Preview image."},
            result.capturedContext};
        publishRoleEvent(core::client::PreviewFrameRole::EditableTool, false, false, transition.warning, std::nullopt);
        return;
    }

    m_editableBacking = core::client::PreviewCropEditingFrameSnapshot{{result.requestId},
                                                                      {result.photo.photoId.value},
                                                                      {result.photo.developRevision},
                                                                      {result.previewSequence},
                                                                      toClientTier(result.tier),
                                                                      *displayFrame,
                                                                      result.capturedContext,
                                                                      result.frameProjection};
    synchronizeCropEditingState(m_editorOrchestrator->previewTargetSize());
    publishRoleEvent(core::client::PreviewFrameRole::EditableTool, false, true, std::nullopt, std::nullopt);
}

// 목적: source-detail 활성화 또는 무효화를 독립 transition으로 발행
// 입력: 없음
// 출력: detail 상태가 반영된 event
void QtPreviewPresentationEventAdapter::recordDetailStateChanged()
{
    synchronizeOwnerState();
    publishEvent(
        false, false, std::nullopt, std::nullopt, std::nullopt, std::nullopt, core::client::PreviewDetailTransition{});
}

// 목적: exact bounded source-detail을 일반 Preview와 별도 snapshot에 투영
// 입력: result: owner가 검증한 detail frame
// 출력: detail frame event 또는 projection warning
void QtPreviewPresentationEventAdapter::recordDetailFrame(const core::orchestration::PreviewResult& result)
{
    if (!acceptFrame(result, core::client::PreviewFrameRole::Detail) || !m_detailRequest ||
        m_detailRequest->activeCapturedContext != result.capturedContext || !m_detailRequest->sourceFrameRequestId ||
        !m_detailRequest->region || result.exactParent != m_detailRequest->exactParent)
    {
        return;
    }
    synchronizeOwnerState();
    const auto image = toDisplayFrame(result.image, result.previewSequence);
    if (!matchesDetailProjection(result))
    {
        auto warning = projectionWarning(result);
        warning.error = {core::client::ClientErrorCode::InvalidArgument, "Exact detail descriptors disagree."};
        publishRoleEvent(core::client::PreviewFrameRole::Detail, false, false, warning, std::nullopt);
        return;
    }
    if (!image)
    {
        publishRoleEvent(core::client::PreviewFrameRole::Detail, false, false, projectionWarning(result), std::nullopt);
        return;
    }
    m_snapshot.detail.frame = core::client::PreviewDetailFrameSnapshot{{result.requestId},
                                                                       *m_detailRequest->sourceFrameRequestId,
                                                                       {result.photo.photoId.value},
                                                                       {result.photo.developRevision},
                                                                       {result.previewSequence},
                                                                       *m_detailRequest->region,
                                                                       *image,
                                                                       result.capturedContext,
                                                                       result.frameProjection,
                                                                       result.exactParent};
    publishRoleEvent(core::client::PreviewFrameRole::Detail, false, true, std::nullopt, std::nullopt);
}

// 목적: role에 대응하는 Adapter의 처리 중 context slot 선택
// 입력: 유효한 concrete Preview role
// 출력: 해당 role의 local delivery context
std::optional<QtPreviewPresentationEventAdapter::ActiveRequestContext>& QtPreviewPresentationEventAdapter::
    activeContext(core::client::PreviewFrameRole role)
{
    switch (role)
    {
    case core::client::PreviewFrameRole::Before:
        return m_activeComparison;
    case core::client::PreviewFrameRole::EditableTool:
        return m_activeCropEditing;
    case core::client::PreviewFrameRole::Detail:
        return m_activeDetail;
    default:
        return m_activeRequest;
    }
}

// 목적: frame의 source/content/draft가 현재 Editor 상태와 일치하는지 확인
// 입력: frame이 보유한 optional captured context
// 출력: 현재 pixels로 보유할 수 있으면 true
bool QtPreviewPresentationEventAdapter::isCurrentContent(
    const std::optional<core::client::PreviewCapturedContext>& context) const
{
    return m_snapshot.selectedPhotoId && (!context || (context->photoId == *m_snapshot.selectedPhotoId &&
                                                       context->sourceBindingToken == m_snapshot.sourceBindingToken &&
                                                       m_snapshot.contentRevision == context->contentRevision &&
                                                       context->draftIdentity == m_snapshot.draftIdentity));
}

// 목적: result의 identity와 projection shape를 검증하고 잘못된 metadata의 publication 차단
// 입력: Core가 수락한 result와 표시 slot role
// 출력: 해당 frame을 그대로 project할 수 있으면 true
bool QtPreviewPresentationEventAdapter::acceptFrame(const core::orchestration::PreviewResult& result,
                                                    core::client::PreviewFrameRole role)
{
    synchronizeOwnerState();
    const auto& context = result.capturedContext;
    const bool currentBefore = context && m_snapshot.selectedPhotoId == context->photoId &&
                               m_snapshot.sourceBindingToken == context->sourceBindingToken &&
                               m_snapshot.contentRevision &&
                               m_snapshot.contentRevision->localMasks == context->contentRevision.localMasks &&
                               m_snapshot.draftIdentity == context->draftIdentity;
    if ((context && !(role == core::client::PreviewFrameRole::Before ? currentBefore : isCurrentContent(context))) ||
        (role == core::client::PreviewFrameRole::Normal && result.previewSequence != m_snapshot.previewSequence.value))
    {
        return false;
    }
    if (!context)
    {
        const auto editor = m_editorOrchestrator->editorSnapshot();
        if (!editor.hasSelection || editor.photoId.value != result.photo.photoId.value ||
            editor.developRevision.value != result.photo.developRevision ||
            (role == core::client::PreviewFrameRole::Normal &&
             result.previewSequence != m_editorOrchestrator->previewSequence()))
        {
            return false;
        }
    }
    if (context && m_editorOrchestrator->acceptedPreviewContext(role) != context)
    {
        return false;
    }
    const bool contextValid = !context || (context->role == role && context->requestId.value == result.requestId &&
                                           context->photoId.value == result.photo.photoId.value &&
                                           context->contentRevision.develop.value == result.photo.developRevision &&
                                           context->previewSequence.value == result.previewSequence);
    const bool projectionValid =
        !result.frameProjection || (context && context->sourceBindingToken.value != 0 &&
                                    core::client::isValidPreviewFrameProjection(*result.frameProjection));
    const bool parentValid =
        !result.exactParent ||
        (role == core::client::PreviewFrameRole::Detail && context && result.frameProjection &&
         core::client::isValidPreviewExactDetailParent(*result.exactParent) &&
         result.exactParent->projection.projectionId == result.frameProjection->projectionId &&
         result.exactParent->projection.canonicalFullGeometry == result.frameProjection->canonicalFullGeometry);
    if (!contextValid || !projectionValid || !parentValid)
    {
        auto warning = projectionWarning(result);
        warning.error = {core::client::ClientErrorCode::InvalidArgument, "Preview frame metadata is inconsistent."};
        publishRoleEvent(role, false, false, warning, std::nullopt);
        return false;
    }
    return !context || m_editorOrchestrator->acceptedPreviewContext(role) == context;
}

// 목적: exact detail의 받은 descriptor만 비교해 canonical origin/extent와 native 크기 검사
// 입력: 캡처된 parent/region에 대응하는 result
// 출력: overflow와 parent 밖 영역이 없고 세 descriptor가 같으면 true
bool QtPreviewPresentationEventAdapter::matchesDetailProjection(const core::orchestration::PreviewResult& result) const
{
    if (!result.exactParent)
    {
        return true;
    }
    if (!m_detailRequest || !m_detailRequest->region || !result.frameProjection || !result.capturedContext)
    {
        return false;
    }
    const auto& parent = *result.exactParent;
    const auto& bounds = parent.projection.canonicalRegion;
    const auto& region = *m_detailRequest->region;
    if (region.width == 0 || region.height == 0 || region.x >= bounds.width || region.y >= bounds.height ||
        region.width > bounds.width - region.x || region.height > bounds.height - region.y)
    {
        return false;
    }
    const auto& child = result.frameProjection->canonicalRegion;
    return child.x == static_cast<std::uint64_t>(bounds.x) + region.x &&
           child.y == static_cast<std::uint64_t>(bounds.y) + region.y && child.width == region.width &&
           child.height == region.height && static_cast<std::uint64_t>(result.image.width()) == region.width &&
           static_cast<std::uint64_t>(result.image.height()) == region.height &&
           parent.context.photoId == result.capturedContext->photoId &&
           parent.context.sourceBindingToken == result.capturedContext->sourceBindingToken &&
           parent.context.contentRevision == result.capturedContext->contentRevision &&
           parent.context.draftIdentity == result.capturedContext->draftIdentity;
}

// 목적: DisplayFrame 변환 실패를 원래 frame의 캡처 context로 전달
// 입력: 변환할 수 없는 result
// 출력: 현재 Editor 값으로 추정하지 않은 typed warning
core::client::PreviewWarning QtPreviewPresentationEventAdapter::projectionWarning(
    const core::orchestration::PreviewResult& result) const
{
    return {toOptionalRequestId(result.requestId),
            toOptionalPhotoId(result.photo.photoId.value),
            {result.photo.developRevision},
            {result.previewSequence},
            {core::client::ClientErrorCode::Unknown, "Unable to project the Preview image."},
            result.capturedContext};
}

// 목적: owner가 발급한 immutable started context로 pending state 등록
// 입력: accepted request의 전체 captured identity
// 출력: role별 started event와 pending context
void QtPreviewPresentationEventAdapter::recordCapturedStarted(const core::client::PreviewCapturedContext& context)
{
    if (!core::client::isValidPreviewFrameRole(context.role) || context.requestId.value == 0 ||
        m_editorOrchestrator->activePreviewContext(context.role) != context)
    {
        return;
    }
    activeContext(context.role) = ActiveRequestContext{
        context.requestId, context.photoId, context.contentRevision.develop, context.previewSequence, context};
    if (context.role == core::client::PreviewFrameRole::Detail)
    {
        m_detailRequest = m_editorOrchestrator->previewDetailState();
    }
    if (context.role == core::client::PreviewFrameRole::EditableTool)
    {
        m_cropRequestConsumer = m_editorOrchestrator->previewCropEditingState().enabled;
        m_editableRequestConsumer = m_editorOrchestrator->previewEditableSourceState().enabled;
    }
    synchronizeOwnerState();
    publishRoleEvent(context.role, true, false, std::nullopt, std::nullopt);
}

// 목적: Adapter 생성 전 accepted request를 owner-issued context로 초기화
// 입력: 없음
// 출력: pending initial state의 frame과 terminal 수신 준비
void QtPreviewPresentationEventAdapter::initializeActiveContexts()
{
    using Role = core::client::PreviewFrameRole;
    for (const auto role : {Role::Normal, Role::Before, Role::EditableTool, Role::Detail})
    {
        const auto context = m_editorOrchestrator->activePreviewContext(role);
        if (context)
        {
            activeContext(role) = ActiveRequestContext{context->requestId,
                                                       context->photoId,
                                                       context->contentRevision.develop,
                                                       context->previewSequence,
                                                       *context};
        }
    }
    m_detailRequest = m_editorOrchestrator->previewDetailState();
    m_cropRequestConsumer = m_snapshot.cropEditing.enabled;
    m_editableRequestConsumer = m_snapshot.editableSource.enabled;
}

// 목적: typed warning을 동일 active context에만 전달
// 입력: 요청 당시 context를 가진 owner warning
// 출력: 다른 stream/frame을 변경하지 않는 warning event
void QtPreviewPresentationEventAdapter::recordCapturedWarning(const core::client::PreviewWarning& warning)
{
    if (!warning.capturedContext || !core::client::isValidPreviewFrameRole(warning.capturedContext->role))
    {
        return;
    }
    const auto& context = *warning.capturedContext;
    const auto& active = activeContext(context.role);
    if (!active || active->capturedContext != context)
    {
        return;
    }
    synchronizeOwnerState();
    publishRoleEvent(context.role, false, false, warning, std::nullopt);
}

// 목적: 원래 request에만 terminal을 한 번 전달하고 retained Final과 처리 중 state 분리
// 입력: owner-issued captured terminal
// 출력: matching active 정리와 role별 terminal event
void QtPreviewPresentationEventAdapter::recordCapturedTerminal(const core::client::PreviewTerminal& terminal)
{
    if (!terminal.capturedContext || !core::client::isValidPreviewFrameRole(terminal.capturedContext->role))
    {
        return;
    }
    const auto& context = *terminal.capturedContext;
    auto& active = activeContext(context.role);
    if (context.requestId.value != 0 && (!active || active->capturedContext != context))
    {
        return;
    }
    if (context.requestId.value != 0)
    {
        active.reset();
    }
    synchronizeOwnerState();
    if (context.requestId.value == 0 && !isCurrentContent(context))
    {
        return;
    }
    if (terminal.state == core::client::PreviewTerminalState::Failed)
    {
        clearFailedFrame(context);
    }
    publishRoleEvent(context.role, false, false, std::nullopt, terminal);
}

// 목적: 실패한 request 자신의 frame만 제거하고 다른 accepted frame 보존
// 입력: 실패한 captured context
// 출력: 해당 role의 matching frame만 정리
void QtPreviewPresentationEventAdapter::clearFailedFrame(const core::client::PreviewCapturedContext& context)
{
    if (context.requestId.value == 0)
    {
        return;
    }
    if (context.role == core::client::PreviewFrameRole::Normal && m_snapshot.currentFrame &&
        m_snapshot.currentFrame->capturedContext == context)
    {
        m_snapshot.currentFrame.reset();
    }
    if (context.role == core::client::PreviewFrameRole::Detail && m_snapshot.detail.frame &&
        m_snapshot.detail.frame->capturedContext == context)
    {
        m_snapshot.detail.frame.reset();
    }
}

// 목적: 공통 typed lifecycle을 네 concrete public transition으로 투영
// 입력: role과 이미 캡처된 started/frame/warning/terminal
// 출력: enabled consumer의 immutable snapshot event
void QtPreviewPresentationEventAdapter::publishRoleEvent(core::client::PreviewFrameRole role,
                                                         bool started,
                                                         bool updated,
                                                         std::optional<core::client::PreviewWarning> warning,
                                                         std::optional<core::client::PreviewTerminal> terminal)
{
    using Role = core::client::PreviewFrameRole;
    if (role == Role::Normal)
    {
        publishEvent(started, updated, std::move(warning), std::move(terminal));
        return;
    }
    if (role == Role::Before)
    {
        publishEvent(
            false,
            false,
            std::nullopt,
            std::nullopt,
            core::client::PreviewComparisonTransition{started, updated, std::move(warning), std::move(terminal)});
        return;
    }
    if (role == Role::Detail)
    {
        publishEvent(false,
                     false,
                     std::nullopt,
                     std::nullopt,
                     std::nullopt,
                     std::nullopt,
                     core::client::PreviewDetailTransition{started, updated, std::move(warning), std::move(terminal)});
        return;
    }
    const bool crop = m_snapshot.cropEditing.enabled || (!updated && m_cropRequestConsumer);
    const bool tool = m_snapshot.editableSource.enabled || (!updated && m_editableRequestConsumer) ||
                      warning.has_value() || terminal.has_value();
    publishEvent(false,
                 false,
                 std::nullopt,
                 std::nullopt,
                 std::nullopt,
                 crop ? std::optional{core::client::PreviewCropEditingTransition{started, updated, warning, terminal}}
                      : std::nullopt,
                 std::nullopt,
                 tool
                     ? std::optional{core::client::PreviewEditableSourceTransition{started, updated, warning, terminal}}
                     : std::nullopt);
}

// 목적: current snapshot과 optional warning/terminal을 모든 active subscription에 fan-out
// 입력: requestStarted/frameUpdated: transition 종류, warning/terminal: 이번 transition payload
// 출력: subscription별 Qt queued callback 등록
void QtPreviewPresentationEventAdapter::publishEvent(
    bool requestStarted,
    bool frameUpdated,
    std::optional<core::client::PreviewWarning> warning,
    std::optional<core::client::PreviewTerminal> terminal,
    std::optional<core::client::PreviewComparisonTransition> comparison,
    std::optional<core::client::PreviewCropEditingTransition> cropEditing,
    std::optional<core::client::PreviewDetailTransition> detail,
    std::optional<core::client::PreviewEditableSourceTransition> editableSource)
{
    if (m_shuttingDown)
    {
        return;
    }
    const core::client::PreviewPresentationEvent event{
        nextEventSequence(),
        false,
        m_snapshot,
        requestStarted,
        frameUpdated,
        std::move(warning),
        std::move(terminal),
        std::move(comparison),
        std::move(cropEditing),
        std::move(detail),
        std::move(editableSource),
    };
    auto subscription = m_subscriptions.begin();
    while (subscription != m_subscriptions.end())
    {
        const SubscriptionStatePtr state = subscription->lock();
        if (state == nullptr || !state->isActive())
        {
            subscription = m_subscriptions.erase(subscription);
            continue;
        }
        if (!enqueueEvent(state, event))
        {
            state->unsubscribe();
        }
        ++subscription;
    }
}

// 목적: 한 subscription에 immutable event를 Qt queued callback으로 등록
// 입력: state: subscription lifetime, event: 전달할 Preview presentation event
// 출력: 전달 불필요 또는 queue 성공이면 true
bool QtPreviewPresentationEventAdapter::enqueueEvent(const SubscriptionStatePtr& state,
                                                     core::client::PreviewPresentationEvent event)
{
    if (!state->isActive())
    {
        return true;
    }
    return QMetaObject::invokeMethod(
        this, [state, event = std::move(event)] { deliverEvent(state, event); }, Qt::QueuedConnection);
}

// 목적: queued immutable event를 active callback 하나에 예외 격리하여 전달
// 입력: state: subscription lifetime, event: 전달할 Preview presentation event
// 출력: 없음
void QtPreviewPresentationEventAdapter::deliverEvent(const SubscriptionStatePtr& state,
                                                     const core::client::PreviewPresentationEvent& event) noexcept
{
    try
    {
        const std::scoped_lock lock(state->mutex);
        if (!state->active)
        {
            return;
        }
        const core::client::PreviewPresentationCallback callback = state->callback;
        callback(event);
    }
    catch (...)
    {
        // Consumer 예외는 Qt event loop와 다른 subscription delivery로 전파하지 않는다.
    }
}

}  // namespace flexraw::ui::facade
