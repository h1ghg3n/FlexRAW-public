#pragma once

#include <optional>

#include <QImage>
#include <QObject>
#include <QSize>

#include "editor_event_client.h"
#include "editor_recipe_client.h"
#include "local_mask_panel.h"
#include "preview_presentation_client.h"

namespace flexraw::ui::editor
{

class LocalMaskOverlay;
class PreviewWidget;

class LocalMaskController final : public QObject
{
    Q_OBJECT

public:
    // 목적: 같은 Editor authority의 neutral ports를 독립 GUI leaf에 연결
    // 입력: clients/sources/view는 controller보다 오래 살며 optional ports는 승인된 capability만 주입
    // 출력: production composition을 생성하지 않는 GUI consumer
    LocalMaskController(core::client::IEditorClient& editorClient,
                        core::client::IEditorStateEventSource& editorEvents,
                        core::client::IPreviewPresentationEventSource& previewEvents,
                        LocalMaskPanel& panel,
                        LocalMaskOverlay& overlay,
                        PreviewWidget& preview,
                        core::client::IEditorRecipeClient* recipe = nullptr,
                        core::client::IPreviewEditableSourceClient* editable = nullptr,
                        core::client::IPreviewDetailClient* detail = nullptr,
                        core::client::IPreviewPresentationClient* viewport = nullptr,
                        QObject* parent = nullptr);
    // 목적: queued callback 차단 후 자신의 attachment/draft만 정리
    // 입력: 없음
    // 출력: 다른 Adapter session은 cancel하지 않음
    ~LocalMaskController() override;
    // 목적: GUI의 준비 상태 조회
    // 입력: 없음
    // 출력: entry/parent/mutation/own-draft 상태
    [[nodiscard]] LocalMaskReadiness readiness() const;
    // 목적: host 전환에서 기존 entry 로직을 재사용
    // 입력: 없음
    // 출력: 독립 Tool consumer를 획득했으면 true
    bool openTool();
    // 목적: 자신의 draft를 처리한 뒤 consumer 해제까지 확인
    // 입력: applyDraft: Apply 또는 Esc 의미
    // 출력: 모든 단계가 성공했으면 true
    bool finishTool(bool applyDraft = true);
    // 목적: composition host가 Crop/Before 전환을 먼저 처리하도록 위임
    // 입력: managed: host가 entry signal을 소비하는지 여부
    // 출력: standalone leaf 기본 동작은 유지
    void setHostManagedEntry(bool managed);
    // 목적: received identity와 일치하는 monitor-presented pixels만 표시
    // 입력: context/projection: 원래 frame 값, image: GUI presentation 결과
    // 출력: 받아들였으면 true
    bool presentToolPixels(const core::client::PreviewCapturedContext& context,
                           const core::client::PreviewFrameProjection& projection,
                           const QImage& image);
    // 목적: 마지막 Tool pixels를 pending 표시용으로만 유지할 수 있는지 확인
    // 입력: 없음
    // 출력: 같은 source/basis의 자기 view이면 true; accepted parent 권한과 무관
    [[nodiscard]] bool hasRetainedToolPresentation() const;
    // 목적: pending 표시용 pixels를 ICC 변환 결과로 교체
    // 입력: context/projection: 마지막 실제 표시 descriptor, image: 변환된 동일 raster
    // 출력: 표시만 교체하고 native detail 권한은 부여하지 않음
    bool presentRetainedToolPixels(const core::client::PreviewCapturedContext& context,
                                   const core::client::PreviewFrameProjection& projection,
                                   const QImage& image);
    // 목적: 요청 중인 exact child의 presentation 결과만 합성
    // 입력: frame: 원래 descriptor, image: GUI presentation 결과
    // 출력: 받아들였으면 true
    bool presentDetailPixels(const core::client::PreviewDetailFrameSnapshot& frame, const QImage& image);

signals:
    // 목적: subscriber 순서와 무관하게 host view 소유권 통지
    // 입력: active: 획득 상태, token: 마지막 immutable read identity
    // 출력: host의 presentation role 갱신
    void toolOwnershipChanged(bool active, core::client::PreviewSourceBindingToken token);
    // 목적: host action enable 상태 갱신
    // 입력: 없음
    // 출력: GUI readiness 재조회
    void readinessChanged();
    // 목적: pixels의 Qt/monitor 변환을 GUI presentation owner에 위임
    // 입력: frame: authoritative Tool frame 복사본
    // 출력: consumer가 presentToolPixels로 결과를 전달
    void toolFrameAvailable(core::client::PreviewEditableSourceFrameSnapshot frame);
    // 목적: native pixels의 presentation을 GUI owner에 위임
    // 입력: frame: matching child descriptor
    // 출력: consumer가 presentDetailPixels로 결과를 전달
    void detailFrameAvailable(core::client::PreviewDetailFrameSnapshot frame);

private:
    enum class Action
    {
        Enabled,
        Delete,
        Move,
        Undo,
        Redo
    };
    // 목적: immutable Editor event의 최신성 확인
    // 입력: event: owner event
    // 출력: stale initial/echo를 거절한 snapshot 반영
    void handleEditor(const core::client::EditorStateEvent& event);
    // 목적: role별 immutable Preview 상태 반영
    // 입력: event: owner event
    // 출력: 준비 상태 및 matching frame 갱신
    void handlePreview(const core::client::PreviewPresentationEvent& event);
    // 목적: 명시적 tool entry/exit 실행
    // 입력: enabled: 사용자 선택
    // 출력: 독립 consumer command
    void setToolEnabled(bool enabled);
    // 목적: selected/new mask draft 시작
    // 입력: kind: 새 shape 또는 existing ID 선택용 빈 값
    // 출력: Runtime-issued session 보관
    void begin(std::optional<core::client::NewLocalMaskKind> kind);
    // 목적: 자신의 draft geometry/EV update
    // 입력: geometry/exposure: feature-scoped patch
    // 출력: returned revision 반영
    bool update(std::optional<core::types::LocalMaskGeometry> geometry, std::optional<float> exposure);
    // 목적: 입력 EV를 확인한 뒤 최신 draft를 한 번 확정
    // 입력: 없음
    // 출력: commit 또는 localized 오류
    void apply();
    // 목적: 자신의 draft만 명시 취소
    // 입력: 없음
    // 출력: committed recipe는 불변
    void cancel();
    // 목적: discrete enabled/delete/reorder/undo/redo를 전달
    // 입력: action: GUI action 종류, offset/enabled: 해당 입력
    // 출력: Runtime aggregate command
    void discrete(Action action, int offset = 0, bool enabled = false);
    // 목적: command 결과를 authoritative 상태로 반영
    // 입력: result: Runtime 응답
    // 출력: 성공 여부
    bool accept(const core::client::EditorResult& result);
    // 목적: error code를 localized GUI 문구로 투영
    // 입력: error: typed failure
    // 출력: technical message 비노출
    void fail(const core::client::ClientError& error);
    // 목적: cached state에서 panel/overlay와 parent 권한 갱신
    // 입력: 없음
    // 출력: history mutation 없는 UI refresh
    void refresh();
    // 목적: accepted Tool parent와 현재 Editor identity 대조
    // 입력: 없음
    // 출력: valid exact parent 또는 빈 값
    [[nodiscard]] std::optional<core::client::PreviewExactDetailParent> currentParent() const;
    // 목적: 자신의 유효 session 확인
    // 입력: allowInvalidated: cancel에도 사용하는지 여부
    // 출력: 같은 Runtime session이면 true
    [[nodiscard]] bool ownsDraft(bool allowInvalidated = false) const;
    // 목적: public view의 bounded detail 요청 전달
    // 입력: source/region: parent-local 값
    // 출력: exact command 또는 무시
    void requestDetail(core::client::PreviewRequestId source, core::client::PreviewSourceRegion region);
    // 목적: 이 controller가 요청한 detail만 취소
    // 입력: 없음
    // 출력: child/presentation 폐기
    void clearDetail();
    // 목적: 실제로 획득한 Tool view의 parent/pixels만 해제
    // 입력: 없음
    // 출력: 이후 inactive 관찰은 Normal presentation을 변경하지 않음
    void releaseView();
    // 목적: 받은 child descriptor의 identity/bounds/raster consistency 확인
    // 입력: frame: public child
    // 출력: matching child이면 true
    [[nodiscard]] bool matchesDetail(const core::client::PreviewDetailFrameSnapshot& frame) const;

    core::client::IEditorClient* m_editorClient;
    core::client::IEditorRecipeClient* m_recipe;
    core::client::IPreviewEditableSourceClient* m_editable;
    core::client::IPreviewDetailClient* m_detail;
    core::client::IPreviewPresentationClient* m_viewport;
    LocalMaskPanel* m_panel;
    LocalMaskOverlay* m_overlay;
    PreviewWidget* m_view;
    core::client::EditorStateSubscriptionHandle m_editorSubscription;
    core::client::PreviewPresentationSubscriptionHandle m_previewSubscription;
    core::client::EditorSnapshot m_editor;
    core::client::PreviewPresentationSnapshot m_preview;
    std::optional<core::types::LocalMaskId> m_selected;
    std::optional<std::uint64_t> m_ownSession;
    std::optional<core::client::PreviewCapturedContext> m_pendingTool;
    std::optional<core::client::PreviewExactDetailParent> m_parent;
    struct RetainedToolPresentation
    {
        core::client::PreviewExactDetailParent descriptor;
        std::optional<core::client::EditorSourceSnapshot> source;
        core::types::LocalMaskSourceBasis sourceBasis;
        core::types::RightAngleRotation rotation;
        QSize rasterSize;
    };
    std::optional<RetainedToolPresentation> m_retainedPresentation;
    std::optional<core::client::PreviewFrameProjection> m_overlayProjection;
    std::optional<core::client::SetPreviewDetailCommand> m_detailCommand;
    std::optional<core::client::PreviewRequestId> m_detailRequest;
    std::uint64_t m_editorSequence{0};
    std::uint64_t m_previewSequence{0};
    bool m_seenEditorEvent{false};
    bool m_seenPreviewEvent{false};
    bool m_entered{false};
    bool m_ownsView{false};
    bool m_notifiedEntered{false};
    bool m_hostManagedEntry{false};
    bool m_refreshing{false};
    QString m_error;
};

}  // namespace flexraw::ui::editor
