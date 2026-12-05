#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

#include <QObject>
#include <QSize>

#include "preview_presentation_client.h"

namespace flexraw::core::develop
{
struct ClippingSummary;
struct ImageHistogram;
}  // namespace flexraw::core::develop

namespace flexraw::core::orchestration
{
class EditorOrchestrator;
struct PreviewResult;
}  // namespace flexraw::core::orchestration

namespace flexraw::ui::facade
{

// 목적: Qt-free histogram snapshot을 기존 Qt Develop panel 값으로 변환
// 입력: snapshot: fixed-width 256-bin RGB/luminance 분석
// 출력: 같은 channel count를 보존한 develop histogram
[[nodiscard]] core::develop::ImageHistogram toDevelopHistogram(const core::client::PreviewHistogramSnapshot& snapshot);

// 목적: Qt-free clipping snapshot을 기존 Qt Preview widget 값으로 변환
// 입력: snapshot: shadow/highlight/전체 pixel count
// 출력: 같은 count를 보존한 develop clipping summary
[[nodiscard]] core::develop::ClippingSummary toDevelopClipping(const core::client::PreviewClippingSnapshot& snapshot);

class QtPreviewPresentationEventAdapter final : public QObject, public core::client::IPreviewPresentationEventSource
{
public:
    // 목적: Editor Preview lifecycle을 Qt-free presentation snapshot/event로 변환
    // 입력: editorOrchestrator: authoritative Preview request owner, parent: Qt lifetime owner
    // 출력: 현재 Qt delivery context에 bound된 adapter
    explicit QtPreviewPresentationEventAdapter(core::orchestration::EditorOrchestrator& editorOrchestrator,
                                               QObject* parent = nullptr);

    // 목적: queued callback을 차단하고 outliving subscription handle을 inactive 상태로 전환
    // 입력: 없음
    // 출력: adapter destruction 이후 callback 없음
    ~QtPreviewPresentationEventAdapter() override;

    // 목적: adapter delivery context에서 initial snapshot과 이후 frame·warning·terminal 구독
    // 입력: callback: immutable Preview presentation event consumer
    // 출력: RAII unsubscribe handle 또는 callback·thread 오류
    [[nodiscard]] core::client::PreviewPresentationSubscriptionResult subscribeToPreviewPresentation(
        core::client::PreviewPresentationCallback callback) override;

private:
    struct SubscriptionState;
    class Subscription;
    using SubscriptionStatePtr = std::shared_ptr<SubscriptionState>;

    struct ActiveRequestContext
    {
        core::client::PreviewRequestId requestId;
        std::optional<core::client::ClientPhotoId> photoId;
        core::client::SessionDevelopRevision developRevision;
        core::client::PreviewSequence previewSequence;
        core::client::PreviewCapturedContext capturedContext;
    };

    // 목적: adapter lifetime에서 0을 사용하지 않는 단조 event sequence 발급
    // 입력: 없음
    // 출력: 다음 Preview presentation event sequence
    [[nodiscard]] core::client::PreviewPresentationEventSequence nextEventSequence() noexcept;

    // 목적: Core owner의 별도 비교 lifecycle signal을 delivery adapter에 연결
    // 입력: 없음
    // 출력: 동일 Qt thread의 direct signal 연결
    void connectComparisonSignals();

    // 목적: Core owner의 crop 편집 source lifecycle signal을 delivery adapter에 연결
    // 입력: 없음
    // 출력: 동일 Qt thread의 direct signal 연결
    void connectCropEditingSignals();

    // 목적: Core owner의 bounded source-detail lifecycle signal을 delivery adapter에 연결
    // 입력: 없음
    // 출력: 동일 Qt thread의 direct signal 연결
    void connectDetailSignals();

    // 목적: Editor owner의 viewport·selection·request state를 presentation snapshot에 동기화
    // 입력: 없음
    // 출력: photo·develop revision·preview sequence가 다른 frame을 제거한 최신 snapshot
    void synchronizeOwnerState();

    // 목적: 현재 사진·viewport와 Core 비교 상태에 맞춰 비교 frame을 보존 또는 폐기
    // 입력: targetSize: owner의 최신 render viewport
    // 출력: 비교 snapshot과 frame validity 동기화
    void synchronizeComparisonState(const QSize& targetSize);

    // 목적: 현재 사진·revision·viewport와 Core crop 편집 상태에 맞춰 full-frame source 보존 또는 폐기
    // 입력: targetSize: owner의 최신 render viewport
    // 출력: crop 편집 snapshot과 frame validity 동기화
    void synchronizeCropEditingState(const QSize& targetSize);

    // 목적: 현재 사진·revision과 Core detail 상태에 맞춰 bounded frame 보존 또는 폐기
    // 입력: 없음
    // 출력: detail snapshot과 frame validity 동기화
    void synchronizeDetailState();

    // 목적: owner state invalidation을 frame 없는 presentation event로 전달
    // 입력: 없음
    // 출력: 최신 snapshot event queue 등록
    void recordOwnerStateChanged();

    // 목적: stale filtering이 끝난 Qt Preview result를 client frame/analysis로 투영
    // 입력: result: current request의 image, analysis와 identity
    // 출력: currentFrame이 갱신된 event 또는 projection warning
    void recordFrame(const core::orchestration::PreviewResult& result);

    // 목적: 비교 활성화 또는 무효화를 독립 transition으로 발행
    // 입력: 없음
    // 출력: 비교 상태가 반영된 event
    void recordComparisonStateChanged();

    // 목적: 기본 Develop frame을 일반 Preview와 별도 snapshot에 투영
    // 입력: result: owner가 검증한 비교 frame
    // 출력: 비교 frame event 또는 projection warning
    void recordComparisonFrame(const core::orchestration::PreviewResult& result);

    // 목적: crop 편집 활성화 또는 무효화를 독립 transition으로 발행
    // 입력: 없음
    // 출력: crop 편집 상태가 반영된 event
    void recordCropEditingStateChanged();

    // 목적: current Develop과 full-frame crop을 가진 frame을 별도 snapshot에 투영
    // 입력: result: owner가 검증한 crop 편집 frame
    // 출력: full-frame event 또는 projection warning
    void recordCropEditingFrame(const core::orchestration::PreviewResult& result);

    // 목적: source-detail 활성화 또는 무효화를 독립 transition으로 발행
    // 입력: 없음
    // 출력: detail 상태가 반영된 event
    void recordDetailStateChanged();

    // 목적: exact bounded source-detail을 일반 Preview와 별도 snapshot에 투영
    // 입력: result: owner가 검증한 detail frame
    // 출력: detail frame event 또는 projection warning
    void recordDetailFrame(const core::orchestration::PreviewResult& result);

    // 목적: concrete role의 처리 중 context slot 조회
    // 입력: 유효한 role
    // 출력: Adapter의 active context 참조
    std::optional<ActiveRequestContext>& activeContext(core::client::PreviewFrameRole role);

    // 목적: 현재 source/content/draft에 matching하는 frame 판정
    // 입력: 보존한 captured context
    // 출력: 현재 content이면 true
    bool isCurrentContent(const std::optional<core::client::PreviewCapturedContext>& context) const;

    // 목적: Core result의 public identity/projection pairing 검사
    // 입력: accepted result와 role
    // 출력: projection 가능하면 true
    bool acceptFrame(const core::orchestration::PreviewResult& result, core::client::PreviewFrameRole role);

    // 목적: exact detail의 parent-local/canonical/native raster descriptor 일치 검사
    // 입력: 캡처된 요청에 대응하는 result
    // 출력: origin/extent를 중복 해석하지 않은 응답이면 true
    bool matchesDetailProjection(const core::orchestration::PreviewResult& result) const;

    // 목적: result의 원래 context로 presentation warning 생성
    // 입력: 변환 실패한 result
    // 출력: typed warning
    core::client::PreviewWarning projectionWarning(const core::orchestration::PreviewResult& result) const;

    // 목적: immutable context의 started event 전달
    // 입력: owner-issued context
    // 출력: role별 active 등록
    void recordCapturedStarted(const core::client::PreviewCapturedContext& context);

    // 목적: Adapter 생성 전 시작한 요청의 owner context를 보존
    // 입력: 없음
    // 출력: 초기 snapshot과 이후 frame/terminal의 context 연결
    void initializeActiveContexts();

    // 목적: immutable warning의 role별 전달
    // 입력: owner-issued warning
    // 출력: matching request warning
    void recordCapturedWarning(const core::client::PreviewWarning& warning);

    // 목적: processing terminal과 retained pixels 수명 분리
    // 입력: owner-issued terminal
    // 출력: matching active 정리와 한 terminal
    void recordCapturedTerminal(const core::client::PreviewTerminal& terminal);

    // 목적: 실패한 request에 속한 frame만 정리
    // 입력: failed context
    // 출력: matching frame 제거
    void clearFailedFrame(const core::client::PreviewCapturedContext& context);

    // 목적: 네 concrete role의 transition 전달
    // 입력: captured lifecycle와 frame 갱신 여부
    // 출력: consumer별 immutable event
    void publishRoleEvent(core::client::PreviewFrameRole role,
                          bool started,
                          bool updated,
                          std::optional<core::client::PreviewWarning> warning,
                          std::optional<core::client::PreviewTerminal> terminal);

    // 목적: current snapshot과 optional warning/terminal을 모든 active subscription에 fan-out
    // 입력: requestStarted/frameUpdated: transition 종류, warning/terminal: 이번 transition payload
    // 출력: subscription별 Qt queued callback 등록
    void publishEvent(bool requestStarted,
                      bool frameUpdated,
                      std::optional<core::client::PreviewWarning> warning,
                      std::optional<core::client::PreviewTerminal> terminal,
                      std::optional<core::client::PreviewComparisonTransition> comparison = std::nullopt,
                      std::optional<core::client::PreviewCropEditingTransition> cropEditing = std::nullopt,
                      std::optional<core::client::PreviewDetailTransition> detail = std::nullopt,
                      std::optional<core::client::PreviewEditableSourceTransition> editableSource = std::nullopt);

    // 목적: 한 subscription에 immutable event를 Qt queued callback으로 등록
    // 입력: state: subscription lifetime, event: 전달할 Preview presentation event
    // 출력: 전달 불필요 또는 queue 성공이면 true
    [[nodiscard]] bool enqueueEvent(const SubscriptionStatePtr& state, core::client::PreviewPresentationEvent event);

    // 목적: queued immutable event를 active callback 하나에 예외 격리하여 전달
    // 입력: state: subscription lifetime, event: 전달할 Preview presentation event
    // 출력: 없음
    static void deliverEvent(const SubscriptionStatePtr& state,
                             const core::client::PreviewPresentationEvent& event) noexcept;

    core::orchestration::EditorOrchestrator* m_editorOrchestrator{nullptr};
    core::client::PreviewPresentationSnapshot m_snapshot;
    std::optional<ActiveRequestContext> m_activeRequest;
    std::optional<ActiveRequestContext> m_activeComparison;
    std::optional<ActiveRequestContext> m_activeCropEditing;
    std::optional<ActiveRequestContext> m_activeDetail;
    std::optional<core::client::PreviewCropEditingFrameSnapshot> m_editableBacking;
    std::optional<core::client::PreviewDetailCommandState> m_detailRequest;
    bool m_cropRequestConsumer{false};
    bool m_editableRequestConsumer{false};
    std::optional<QSize> m_comparisonViewport;
    std::vector<std::weak_ptr<SubscriptionState>> m_subscriptions;
    std::uint64_t m_nextEventSequence{1};
    bool m_shuttingDown{false};
};

}  // namespace flexraw::ui::facade
