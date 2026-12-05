#pragma once

#include <array>
#include <optional>

#include <QHash>
#include <QObject>
#include <QSize>
#include <QTimer>

#include "develop_history.h"
#include "editor_client.h"
#include "editor_contracts.h"
#include "editor_recipe_client.h"
#include "preview_presentation_client.h"

namespace flexraw::core::orchestration
{

class CatalogOrchestrator;
class PreviewOrchestrator;
struct CatalogSourceUpdate;

class EditorOrchestrator final : public QObject,
                                 public client::IEditorClient,
                                 public client::IPreviewPresentationClient,
                                 public client::IPreviewComparisonClient,
                                 public client::IPreviewCropEditingClient,
                                 public client::IPreviewEditableSourceClient,
                                 public client::IPreviewDetailClient,
                                 public client::IEditorRecipeClient
{
    Q_OBJECT

public:
    // 목적: editor session을 catalog-backed persistence와 preview use case에 연결
    // 입력: Preview/Catalog owner, persistence mode, Qt parent와 검증된 full-recipe processing 지원 여부
    // 출력: persisted develop state를 load/save할 수 있는 EditorOrchestrator 객체
    EditorOrchestrator(PreviewOrchestrator& previewOrchestrator,
                       CatalogOrchestrator& catalogOrchestrator,
                       client::EditorPersistenceMode persistenceMode = client::EditorPersistenceMode::ExplicitOnly,
                       QObject* parent = nullptr,
                       bool localMaskProcessingAvailable = false);

    // 목적: accepted projection에서 mask draft를 시작
    // 입력: photo/content/projection identity와 신규 종류 또는 기존 mask ID
    // 출력: active draft snapshot 또는 typed 오류
    [[nodiscard]] client::EditorResult beginLocalMaskEdit(const client::BeginLocalMaskEditCommand& command) override;

    // 목적: history/persistence를 바꾸지 않고 draft만 갱신
    // 입력: 최신 session/draft/projection identity와 geometry/EV patch
    // 출력: 단조 draft revision snapshot 또는 오류
    [[nodiscard]] client::EditorResult updateLocalMaskDraft(
        const client::UpdateLocalMaskDraftCommand& command) override;

    // 목적: 최신 draft를 하나의 aggregate history로 확정
    // 입력: session/base content/draft/projection identity
    // 출력: committed snapshot 또는 오류
    [[nodiscard]] client::EditorResult commitLocalMaskEdit(const client::CommitLocalMaskEditCommand& command) override;

    // 목적: active mask draft만 취소
    // 입력: session ID
    // 출력: committed snapshot 또는 stale token 오류
    [[nodiscard]] client::EditorResult cancelLocalMaskEdit(std::uint64_t sessionId) override;

    // 목적: mask enabled를 한 history 단위로 변경
    // 입력: identity와 enabled 값
    // 출력: aggregate snapshot 또는 오류
    [[nodiscard]] client::EditorResult setLocalMaskEnabled(const client::SetLocalMaskEnabledCommand& command) override;

    // 목적: mask를 삭제하고 마지막 삭제면 basis도 정리
    // 입력: photo/content/mask identity
    // 출력: aggregate snapshot 또는 오류
    [[nodiscard]] client::EditorResult removeLocalMask(const client::RemoveLocalMaskCommand& command) override;

    // 목적: stable ID 전체 permutation으로 순서 변경
    // 입력: photo/content identity와 순서
    // 출력: aggregate snapshot 또는 오류
    [[nodiscard]] client::EditorResult reorderLocalMasks(const client::ReorderLocalMasksCommand& command) override;

    // 목적: global/local aggregate history를 되돌림
    // 입력: photo/content identity
    // 출력: 전체 recipe snapshot 또는 오류
    [[nodiscard]] client::EditorResult undoEditor(const client::EditorRecipeCommandTarget& target) override;

    // 목적: global/local aggregate history를 재적용
    // 입력: photo/content identity
    // 출력: 전체 recipe snapshot 또는 오류
    [[nodiscard]] client::EditorResult redoEditor(const client::EditorRecipeCommandTarget& target) override;

    // 목적: editor session의 debounce와 active preview를 수명 종료 전에 취소
    // 입력: 없음
    // 출력: session-owned request가 남지 않음
    ~EditorOrchestrator() override;

    // 목적: 현재 Editor session의 immutable Qt-free state 조회
    // 입력: 없음
    // 출력: selection, Develop state, source capability와 history snapshot
    [[nodiscard]] client::EditorSnapshot editorSnapshot() const override;

    // 목적: Qt-free viewport command를 기존 Preview target과 resize coalescing에 전달
    // 입력: command: 양수 fixed-width pixel 크기
    // 출력: 적용된 viewport 또는 validation 오류
    [[nodiscard]] client::PreviewViewportResult setPreviewViewport(
        const client::SetPreviewViewportCommand& command) override;

    // 목적: 현재 accepted Preview request의 향후 frame publication과 processing 취소
    // 입력: requestId: owner가 발급해 presentation snapshot에 공개한 identity
    // 출력: 취소된 identity 또는 stale·validation 오류
    [[nodiscard]] client::PreviewRequestCancelResult cancelPreviewRequest(client::PreviewRequestId requestId) override;

    // 목적: 현재 Editor selection의 기본 Develop Preview 비교를 시작하거나 해제
    // 입력: command: 비교 활성화 여부
    // 출력: 비교 상태와 accepted request identity 또는 validation/submit 오류
    [[nodiscard]] client::PreviewComparisonResult setPreviewComparison(
        const client::SetPreviewComparisonCommand& command) override;

    // 목적: 현재 보정값을 유지한 full-frame crop 편집 Preview를 시작하거나 해제
    // 입력: command: 활성화 여부
    // 출력: crop 편집 상태와 accepted request identity 또는 validation/submit 오류
    [[nodiscard]] client::PreviewCropEditingResult setPreviewCropEditing(
        const client::SetPreviewCropEditingCommand& command) override;

    // 목적: 현재 Final frame identity에 묶인 bounded source-detail Preview를 시작하거나 해제
    // 입력: command: source frame identity와 crop-local pixel region
    // 출력: detail 상태와 accepted request identity 또는 stale·validation/submit 오류
    [[nodiscard]] client::PreviewDetailResult setPreviewDetail(const client::SetPreviewDetailCommand& command) override;

    // 목적: delivery adapter가 현재 authoritative 비교 활성 상태와 request ID 조회
    // 입력: 없음
    // 출력: frame 복제를 포함하지 않는 비교 command state
    [[nodiscard]] client::PreviewComparisonCommandState previewComparisonState() const noexcept;

    // 목적: delivery adapter가 authoritative crop 편집 활성 상태와 request ID 조회
    // 입력: 없음
    // 출력: frame 복제를 포함하지 않는 crop 편집 command state
    [[nodiscard]] client::PreviewCropEditingCommandState previewCropEditingState() const noexcept;

    // 목적: delivery adapter가 authoritative source-detail 활성 상태와 identity 조회
    // 입력: 없음
    // 출력: frame 복제를 포함하지 않는 detail command state
    [[nodiscard]] client::PreviewDetailCommandState previewDetailState() const noexcept;

    // 목적: Legacy Crop 상태와 독립으로 공통 uncropped source consumer 설정
    // 입력: enable choice
    // 출력: 동일 owner의 source request state
    [[nodiscard]] client::PreviewEditableSourceResult setPreviewEditableSource(
        const client::SetPreviewEditableSourceCommand& command) override;

    // 목적: 독립 editable-source consumer의 현재 상태 조회
    // 입력: 없음
    // 출력: requested flag와 active context
    [[nodiscard]] client::PreviewEditableSourceCommandState previewEditableSourceState() const;

    // 목적: Adapter가 owner-issued active/accepted context를 role별로 읽음
    // 입력: concrete Preview role
    // 출력: immutable context 또는 해당 참조가 없으면 빈 값
    [[nodiscard]] std::optional<client::PreviewCapturedContext> activePreviewContext(
        client::PreviewFrameRole role) const;

    // 목적: processing 완료와 별개로 마지막 accepted pixel context 조회
    // 입력: concrete Preview role
    // 출력: 마지막 accepted context; 현재 content와의 비교는 captured 값을 사용
    [[nodiscard]] std::optional<client::PreviewCapturedContext> acceptedPreviewContext(
        client::PreviewFrameRole role) const;

    // 목적: 새로운 exact detail이 사용할 수 있는 retained Final parent 조회
    // 입력: Normal 또는 EditableTool role
    // 출력: 현재 source/content에 유효한 exact parent 또는 빈 값
    [[nodiscard]] std::optional<client::PreviewExactDetailParent> previewExactDetailParent(
        client::PreviewFrameRole role) const;

    // 목적: 현재 source read identity를 path/hash 없이 Adapter에 제공
    // 입력: 없음
    // 출력: opaque token; source context가 없으면 0
    [[nodiscard]] client::PreviewSourceBindingToken previewSourceBindingToken() const noexcept;

    // 목적: Preview presentation adapter가 현재 target 크기를 owner context에서 조회
    // 입력: 없음
    // 출력: 아직 설정되지 않았으면 빈 QSize, 아니면 양수 pixel 크기
    [[nodiscard]] QSize previewTargetSize() const noexcept;

    // 목적: Preview presentation adapter가 현재 latest-wins sequence를 조회
    // 입력: 없음
    // 출력: 선택·편집·resize transition에 따라 증가한 sequence
    [[nodiscard]] types::PreviewSequence previewSequence() const noexcept;

    // 목적: Preview presentation adapter가 현재 accepted request identity를 조회
    // 입력: 없음
    // 출력: active request가 없으면 0, 있으면 owner-issued identity
    [[nodiscard]] types::RequestId activePreviewRequestId() const noexcept;

    // 목적: Folder scan source를 active Catalog에 등록·resolve하고 Editor session으로 선택
    // 입력: command: normalized absolute UTF-8 source와 표시 metadata
    // 출력: stable Photo identity가 발급된 snapshot 또는 validation·Catalog 오류
    [[nodiscard]] client::EditorResult activateSource(const client::ActivateEditorSourceCommand& command) override;

    // 목적: active Catalog의 stable PhotoId를 현재 Editor session으로 선택
    // 입력: command: 선택할 fixed-width Photo identity
    // 출력: 선택 후 snapshot 또는 validation·Catalog·Develop load 오류
    [[nodiscard]] client::EditorResult selectPhoto(const client::SelectEditorPhotoCommand& command) override;

    // 목적: 현재 Editor selection과 해당 Photo의 session-local Develop state를 폐기
    // 입력: 없음
    // 출력: 다른 Photo history와 persisted data를 유지한 선택되지 않은 snapshot
    [[nodiscard]] client::EditorResult clearEditorSelection() override;

    // 목적: 현재 Photo의 Develop parameter를 검증하고 session state에 반영
    // 입력: command: Qt-free Develop parameter 전체 값
    // 출력: 변경 후 snapshot 또는 selection·source·validation 오류
    [[nodiscard]] client::EditorResult updateDevelopParams(const client::UpdateDevelopParamsCommand& command) override;

    // 목적: 연속 Develop parameter 조작을 하나의 undo 단위로 시작
    // 입력: 없음
    // 출력: Adjustment가 활성화된 snapshot 또는 현재 state 오류
    [[nodiscard]] client::EditorResult beginAdjustment() override;

    // 목적: 현재 연속 Adjustment를 종료하고 undo 단위를 확정
    // 입력: 없음
    // 출력: Adjustment가 종료된 snapshot 또는 현재 state 오류
    [[nodiscard]] client::EditorResult endAdjustment() override;

    // 목적: 현재 Photo의 마지막 Develop Adjustment를 되돌림
    // 입력: 없음
    // 출력: 되돌린 snapshot 또는 selection·history 상태 오류
    [[nodiscard]] client::EditorResult undoDevelop() override;

    // 목적: 현재 Photo에서 마지막으로 되돌린 Develop Adjustment를 다시 적용
    // 입력: 없음
    // 출력: 다시 적용한 snapshot 또는 selection·history 상태 오류
    [[nodiscard]] client::EditorResult redoDevelop() override;

    // 목적: dirty Develop state를 optimistic persisted revision으로 저장
    // 입력: 없음
    // 출력: 저장된 baseline과 revision snapshot 또는 conflict·database 오류
    [[nodiscard]] client::EditorResult saveDevelopState() override;

    // 목적: 현재 editor session의 immutable state snapshot 반환
    // 입력: 없음
    // 출력: 선택 사진, params, revision과 history 상태
    [[nodiscard]] EditorState state() const;

    // 목적: Folder photo를 active Catalog에 등록·resolve하고 stable Editor session 시작
    // 입력: entry: scan된 supported photo, targetSize: 현재 preview viewport 크기
    // 출력: 선택 state 또는 registration·catalog/source validation 오류
    [[nodiscard]] EditorStateResult activatePhoto(const catalog::CatalogEntry& entry, const QSize& targetSize);

    // 목적: catalog PhotoId를 resolve하고 persisted develop state로 editor selection 구성
    // 입력: photoId: catalog-local identity, targetSize: 현재 preview viewport 크기
    // 출력: 선택 state 또는 catalog/source validation 오류
    [[nodiscard]] EditorStateResult selectCatalogPhoto(types::PhotoId photoId, const QSize& targetSize);

    // 목적: 현재 catalog-backed 사진의 develop state를 optimistic revision으로 저장
    // 입력: 없음
    // 출력: persisted baseline이 갱신된 state 또는 conflict·session 오류
    [[nodiscard]] EditorStateResult saveCurrentPhoto();

    // 목적: 현재 선택과 해당 Photo의 session-local Develop state 및 진행 중 preview 정리
    // 입력: 없음
    // 출력: 다른 Photo history와 persisted data를 유지한 선택되지 않은 editor state
    void clearSelection();

    // 목적: 현재 사진의 develop params를 갱신하고 debounce된 preview 예약
    // 입력: params: 새 develop 값, targetSize: 현재 preview viewport 크기
    // 출력: 실제 state가 변경되면 true
    [[nodiscard]] bool updateDevelopParams(const types::DevelopParams& params, const QSize& targetSize);

    // 목적: 변경된 preview viewport 크기를 반영해 resize가 끝난 뒤 final preview 예약
    // 입력: targetSize: layout 적용 후 preview viewport 크기
    // 출력: 유효한 선택에서 실제 target 크기가 변경됐으면 true
    [[nodiscard]] bool updatePreviewTargetSize(const QSize& targetSize);

    // 목적: Activity client가 지정한 현재 preview request를 실제 owner에서 취소
    // 입력: requestId: 현재 Editor session의 accepted preview identity
    // 출력: current request를 취소했으면 true
    bool cancelPreviewRequest(types::RequestId requestId);

    // 목적: 연속 parameter 조작을 하나의 undo 단계로 시작
    // 입력: 없음
    // 출력: 없음
    void beginEdit();

    // 목적: 현재 연속 parameter 조작을 종료
    // 입력: 없음
    // 출력: 없음
    void endEdit();

    // 목적: 현재 사진의 마지막 develop 변경을 되돌리고 preview 예약
    // 입력: targetSize: 현재 preview viewport 크기
    // 출력: 변경된 editor state 또는 가능한 undo가 없으면 빈 값
    [[nodiscard]] std::optional<EditorState> undo(const QSize& targetSize);

    // 목적: 현재 사진에서 되돌린 develop 변경을 다시 적용하고 preview 예약
    // 입력: targetSize: 현재 preview viewport 크기
    // 출력: 변경된 editor state 또는 가능한 redo가 없으면 빈 값
    [[nodiscard]] std::optional<EditorState> redo(const QSize& targetSize);

signals:
    // 목적: 독립 editable-source consumer의 state 변경 통지
    // 입력: 없음; Adapter가 immutable state를 캡처
    // 출력: state signal
    void previewEditableSourceStateChanged();

    // 목적: 공통 uncropped source의 실제 accepted frame 전달
    // 입력: 같은 owner result; Crop/Tool은 같은 frame storage를 project
    // 출력: shared-source frame signal
    void previewEditableSourceUpdated(const PreviewResult& result);
    // 목적: accepted request의 캡처 context를 추정 없이 Adapter로 전달
    // 입력: owner-issued immutable context
    // 출력: typed started signal
    void previewCapturedStarted(const flexraw::core::client::PreviewCapturedContext& context);

    // 목적: warning의 요청 당시 context와 오류를 전달
    // 입력: captured warning
    // 출력: typed warning signal
    void previewCapturedWarning(const flexraw::core::client::PreviewWarning& warning);

    // 목적: 처리 중 request와 retained frame을 분리해 정확한 terminal 전달
    // 입력: captured terminal; 현재 snapshot fallback 금지
    // 출력: typed terminal signal
    void previewCapturedTerminal(const flexraw::core::client::PreviewTerminal& terminal);
    // 목적: Qt-free Editor snapshot 의미가 변경됐음을 event adapter에 알림
    // 입력: 없음; adapter가 owner context에서 immutable snapshot을 즉시 capture
    // 출력: 없음
    void editorSnapshotChanged();

    // 목적: viewport 또는 Editor transition 뒤 Preview presentation snapshot invalidation 전달
    // 입력: 없음; adapter가 owner context에서 최신 state를 capture
    // 출력: 없음
    void previewPresentationStateChanged();

    // 목적: 현재 Editor preview request가 owner에 accepted됐음을 adapter에 전달
    // 입력: requestId: accepted preview request identity
    // 출력: 없음
    void previewStarted(types::RequestId requestId);

    // 목적: 현재 editor state와 일치하는 progressive preview 전달
    // 입력: result: stale result가 제거된 preview frame
    // 출력: 없음
    void previewUpdated(const PreviewResult& result);

    // 목적: 현재 preview의 비치명적 pipeline 경고 전달
    // 입력: issue: 현재 request identity와 technical error
    // 출력: 없음
    void previewWarning(const PreviewIssue& issue);

    // 목적: 현재 preview request 정상 완료 전달
    // 입력: requestId: 완료된 request 식별자
    // 출력: 없음
    void previewCompleted(types::RequestId requestId);

    // 목적: 현재 preview 제출 또는 pipeline 실패 전달
    // 입력: issue: 현재 editor snapshot과 technical error
    // 출력: 없음
    void previewFailed(const PreviewIssue& issue);

    // 목적: 외부 원인으로 현재 preview request가 취소됐음을 전달
    // 입력: requestId: 취소된 request 식별자
    // 출력: 없음
    void previewCancelled(types::RequestId requestId);

    // 목적: 비교 활성화·해제 또는 frame invalidation을 delivery adapter에 통지
    // 입력: 없음
    // 출력: 없음
    void previewComparisonStateChanged();

    // 목적: 기본 Develop 비교의 accepted request identity를 별도로 통지
    // 입력: requestId: owner가 발급한 비교 request identity
    // 출력: 없음
    void previewComparisonStarted(types::RequestId requestId);

    // 목적: 현재 비교 요청에 속하는 frame만 delivery adapter에 전달
    // 입력: result: 사진·source·viewport가 검증된 비교 frame
    // 출력: 없음
    void previewComparisonUpdated(const PreviewResult& result);

    // 목적: 비교 frame이 유효해도 남길 수 있는 pipeline warning 전달
    // 입력: issue: 비교 request의 diagnostic issue
    // 출력: 없음
    void previewComparisonWarning(const PreviewIssue& issue);

    // 목적: accepted 비교 요청의 정상 terminal을 한 번 전달
    // 입력: requestId: 완료된 비교 request identity
    // 출력: 없음
    void previewComparisonCompleted(types::RequestId requestId);

    // 목적: accepted 비교 요청의 실패 terminal을 일반 Preview와 분리
    // 입력: issue: 실패한 비교 request와 error
    // 출력: 없음
    void previewComparisonFailed(const PreviewIssue& issue);

    // 목적: accepted 비교 요청의 취소 terminal을 한 번 전달
    // 입력: requestId: 취소된 비교 request identity
    // 출력: 없음
    void previewComparisonCancelled(types::RequestId requestId);

    // 목적: crop 편집 Preview 활성화·해제 또는 frame invalidation 통지
    // 입력: 없음
    // 출력: 없음
    void previewCropEditingStateChanged();

    // 목적: crop 편집 source의 accepted request identity 통지
    // 입력: requestId: owner가 발급한 identity
    // 출력: 없음
    void previewCropEditingStarted(types::RequestId requestId);

    // 목적: 현재 보정값과 full-frame crop을 가진 crop 편집 source 전달
    // 입력: result: stale filtering을 통과한 full-frame Preview
    // 출력: 없음
    void previewCropEditingUpdated(const PreviewResult& result);

    // 목적: crop 편집 source의 비치명적 pipeline 경고 전달
    // 입력: issue: accepted crop 편집 request의 diagnostic issue
    // 출력: 없음
    void previewCropEditingWarning(const PreviewIssue& issue);

    // 목적: crop 편집 source의 정상 terminal 전달
    // 입력: requestId: 완료된 request identity
    // 출력: 없음
    void previewCropEditingCompleted(types::RequestId requestId);

    // 목적: crop 편집 source의 실패 terminal 전달
    // 입력: issue: 실패한 request와 error
    // 출력: 없음
    void previewCropEditingFailed(const PreviewIssue& issue);

    // 목적: crop 편집 source의 취소 terminal 전달
    // 입력: requestId: 취소된 request identity
    // 출력: 없음
    void previewCropEditingCancelled(types::RequestId requestId);

    // 목적: source-detail 활성화·해제 또는 frame invalidation 통지
    // 입력: 없음
    // 출력: 없음
    void previewDetailStateChanged();

    // 목적: bounded source-detail의 accepted request identity 통지
    // 입력: requestId: owner가 발급한 identity
    // 출력: 없음
    void previewDetailStarted(types::RequestId requestId);

    // 목적: 현재 Final frame identity와 일치하는 bounded source-detail 전달
    // 입력: result: stale filtering을 통과한 exact-region Preview
    // 출력: 없음
    void previewDetailUpdated(const PreviewResult& result);

    // 목적: source-detail의 비치명적 pipeline 경고 전달
    // 입력: issue: accepted detail request의 diagnostic issue
    // 출력: 없음
    void previewDetailWarning(const PreviewIssue& issue);

    // 목적: source-detail의 정상 terminal 전달
    // 입력: requestId: 완료된 request identity
    // 출력: 없음
    void previewDetailCompleted(types::RequestId requestId);

    // 목적: source-detail의 실패 terminal 전달
    // 입력: issue: 실패한 request와 error
    // 출력: 없음
    void previewDetailFailed(const PreviewIssue& issue);

    // 목적: source-detail의 취소 terminal 전달
    // 입력: requestId: 취소된 request identity
    // 출력: 없음
    void previewDetailCancelled(types::RequestId requestId);

private:
    // 목적: 두 uncropped consumer가 공유하는 단일 request를 제출하고 backing state 기록
    // 입력: full-frame effective request
    // 출력: accepted ID 또는 error; consumer flags는 caller가 소유
    [[nodiscard]] PreviewSubmissionResult submitEditableSourceRequest(PreviewRequest& request);

    // 목적: active flag를 유지한 채 이전 공통 source processing만 취소
    // 입력: 없음
    // 출력: captured terminal; retained frame lifetime은 별도
    void cancelEditableSourceRequest();

    // 목적: viewport 교체에서 consumer 선택을 유지하고 이전 pixels와 processing 무효화
    // 입력: 없음
    // 출력: old parent 폐기와 matching cancellation; consumer는 pending 상태 유지
    void invalidateEditableSourceForViewport();

    // 목적: normal update 뒤 활성 uncropped consumer의 새 content/viewport source를 coalesce
    // 입력: 없음
    // 출력: 필요한 경우 같은 owner에서 source refresh
    void refreshEditableSource();

    // 목적: 공통 source의 retained metadata를 정리하고 독립 consumer pending 여부 유지
    // 입력: 같은 basis relink에서 consumer를 유지할지 여부
    // 출력: source state 변경; active terminal은 caller가 발행
    void clearEditableSourceMetadata(bool keepConsumer);

    // 목적: 정상 same-bytes source binding 갱신에서 tool session을 유지할 수 있는지 확인
    // 입력: 새 Catalog source record
    // 출력: 같은 verified basis이면 true
    [[nodiscard]] bool canKeepEditableSource(const catalog::CatalogPhotoRecord& photo) const;

    // 목적: accepted ID가 없는 submit failure의 원래 context를 전달
    // 입력: immutable request와 submit error
    // 출력: request ID 0의 captured context와 typed Failed event
    [[nodiscard]] client::PreviewCapturedContext reportPreviewSubmissionFailure(const PreviewRequest& request,
                                                                                const types::CoreError& error);
    // 목적: accepted request의 context와 geometry 입력을 bounded role slot에 보관
    // 입력: immutable request와 accepted ID
    // 출력: 저장 및 typed started event
    void recordPreviewContext(const PreviewRequest& request, types::RequestId requestId);

    // 목적: 알려진 accepted context에만 terminal 발행
    // 입력: role/ID/state와 optional error
    // 출력: active context 정리와 한 번의 typed terminal
    void finishPreviewContext(client::PreviewFrameRole role,
                              types::RequestId requestId,
                              client::PreviewTerminalState state,
                              std::optional<types::CoreError> error = std::nullopt);

    // 목적: immutable issue context를 matching owner role의 warning으로 투영
    // 입력: worker issue
    // 출력: typed warning 또는 stale issue 무시
    void publishCapturedWarning(const PreviewIssue& issue);

    // 목적: 결과 context가 같은 role의 accepted 요청인지 검사
    // 입력: result와 expected role
    // 출력: 모든 captured field가 일치하면 true
    [[nodiscard]] bool isCurrentPreviewContext(const PreviewResult& result, client::PreviewFrameRole role) const;

    // 목적: source/geometry를 검증해 frame projection을 붙이고 role별 결과 전달
    // 입력: accepted worker result와 concrete role
    // 출력: immutable frame 또는 matching typed failure
    void publishProjectedPreview(const PreviewResult& result, client::PreviewFrameRole role);

    // 목적: 검증된 sampling proof와 immutable effective geometry를 neutral projection으로 연결
    // 입력: 갱신할 frame과 concrete role
    // 출력: 오류 또는 검증된 optional projection
    [[nodiscard]] std::optional<types::CoreError> preparePreviewProjection(PreviewResult& result,
                                                                           client::PreviewFrameRole role);

    struct PreviewGeometryCapture
    {
        types::NormalizedCrop crop;
        types::RightAngleRotation rotation{types::RightAngleRotation::None};
        bool requireVerifiedRasterSource{false};
    };

    std::array<std::optional<client::PreviewCapturedContext>, 4> m_activePreviewContexts;
    std::array<std::optional<client::PreviewCapturedContext>, 4> m_acceptedPreviewContexts;
    std::array<std::optional<PreviewGeometryCapture>, 4> m_previewGeometryCaptures;
    std::array<bool, 4> m_finalPreviewRequiresVerifiedRasterSource{};
    std::optional<client::PreviewExactDetailParent> m_normalFinalParent;
    std::optional<client::PreviewExactDetailParent> m_editableFinalParent;
    std::optional<client::PreviewExactDetailParent> m_detailExactParent;
    std::optional<types::LocalMaskSourceBasis> m_beforeProjectionBasis;
    std::optional<client::PreviewFrameProjection> m_beforeProjection;
    // 목적: 공통 timer와 preview event 연결을 먼저 구성하는 delegating constructor
    // 입력: previewOrchestrator: preview request 실행자, parent: Qt 부모 object
    // 출력: public catalog-backed constructor가 완성할 내부 EditorOrchestrator 객체
    explicit EditorOrchestrator(PreviewOrchestrator& previewOrchestrator, QObject* parent);

    // 목적: Preview worker 결과를 일반 Preview와 기본 Develop 비교 owner로 분리
    // 입력: 없음
    // 출력: 비교 frame·warning·terminal signal 연결
    void connectPreviewComparisonSignals();

    // 목적: Preview worker 결과를 crop 편집 source lifecycle로 분리
    // 입력: 없음
    // 출력: crop 편집 frame·warning·terminal signal 연결
    void connectPreviewCropEditingSignals();

    // 목적: Preview worker 결과를 bounded source-detail lifecycle로 분리
    // 입력: 없음
    // 출력: detail frame·warning·terminal signal 연결
    void connectPreviewDetailSignals();

    enum class PreviewTiming
    {
        Debounced,
        Immediate,
    };

    // 목적: Editor와 Preview의 Qt-free snapshot invalidation을 한 state transition에서 publish
    // 입력: 없음
    // 출력: client event adapter 알림
    void publishStateChanged();

    // 목적: 현재 state를 full-quality final preview로 예약
    // 입력: targetSize: preview viewport 크기, progression: source tier 정책, timing: 제출 시점
    // 출력: 기존 request 취소와 final preview sequence 증가
    void scheduleFinalPreview(const QSize& targetSize, PreviewProgression progression, PreviewTiming timing);

    // 목적: 연속 입력의 최신 state를 최대 frame rate로 제한해 interactive preview 예약
    // 입력: targetSize: preview viewport 크기
    // 출력: leading request 즉시 제출 또는 trailing request coalescing
    void scheduleInteractivePreview(const QSize& targetSize);

    // 목적: throttle 구간에 coalescing된 최신 interactive preview 제출
    // 입력: 없음
    // 출력: pending request 제출과 다음 throttle 구간 시작
    void submitPendingInteractivePreview();

    // 목적: 현재 edit transaction과 interactive scheduling 상태 종료
    // 입력: submitFinalPreview: 변경된 state의 final preview 즉시 제출 여부
    // 출력: history transaction 종료와 선택적 final request 제출
    void finishEdit(bool submitFinalPreview);

    // 목적: 마지막 editor 입력을 immutable preview request로 제출
    // 입력: 없음
    // 출력: accepted request 저장 또는 previewFailed signal
    void submitPreview();

    // 목적: 현재 accepted preview request의 향후 결과 publish 취소
    // 입력: 없음
    // 출력: active owner request를 취소했으면 true
    bool cancelActivePreview();

    // 목적: preview 결과가 현재 editor selection과 revision에 일치하는지 확인
    // 입력: result: PreviewOrchestrator가 전달한 결과
    // 출력: adapter에 전달 가능한 현재 결과이면 true
    [[nodiscard]] bool isCurrentPreview(const PreviewResult& result) const;

    // 목적: 늦은 비교 frame이 아직 같은 session·source·viewport의 요청인지 확인
    // 입력: result: worker가 완료한 비교 Preview frame
    // 출력: 현재 비교 요청과 모든 캡처 identity가 일치하면 true
    [[nodiscard]] bool isCurrentComparison(const PreviewResult& result) const;

    // 목적: 늦은 crop 편집 frame이 현재 session·revision·viewport와 일치하는지 확인
    // 입력: result: worker가 완료한 full-frame Preview
    // 출력: 현재 crop 편집 request와 모든 캡처 identity가 일치하면 true
    [[nodiscard]] bool isCurrentCropEditing(const PreviewResult& result) const;

    // 목적: 늦은 detail frame이 캡처한 Final identity와 현재 session에 일치하는지 확인
    // 입력: result: worker가 완료한 bounded detail frame
    // 출력: 현재 detail 요청과 모든 캡처 identity가 일치하면 true
    [[nodiscard]] bool isCurrentDetail(const PreviewResult& result) const;

    // 목적: 현재 비교 요청을 취소하고 보유한 identity와 활성 상태 정리
    // 입력: 없음
    // 출력: accepted 요청이 있었으면 Cancelled terminal과 상태 변경 signal
    void clearPreviewComparison();

    // 목적: 현재 crop 편집 request를 취소하고 보유한 identity와 활성 상태 정리
    // 입력: 없음
    // 출력: accepted 요청이 있었으면 Cancelled terminal과 상태 변경 signal
    void clearPreviewCropEditing(bool keepEditableConsumer = false);

    // 목적: 현재 source-detail request를 취소하고 identity와 활성 상태 정리
    // 입력: 없음
    // 출력: accepted 요청이 있었으면 Cancelled terminal과 상태 변경 signal
    void clearPreviewDetail();

    // 목적: 현재 선택 PhotoId의 background source binding transition을 editor state에 반영
    // 입력: update: 완료된 fingerprint request와 갱신된 catalog photo
    // 출력: processing availability와 필요 시 progressive preview 갱신
    void handleSourceBindingUpdated(const CatalogSourceUpdate& update);

    // 목적: 현재 dirty state를 mode에 따라 debounce된 optimistic save 대상으로 예약
    // 입력: 없음
    // 출력: AutoSave이면 timer가 재시작되고 snapshot state가 Pending으로 전환됨
    void scheduleDevelopPersistence();

    // 목적: debounce 만료 시 현재 선택과 revision이 유지된 dirty state 저장
    // 입력: 없음
    // 출력: 성공하면 Clean, 실패하면 dirty를 보존한 Failed snapshot 발행
    void performAutoSave();

    // 목적: AutoSave mode의 pending/failed dirty state를 selection 전환 전에 동기 저장
    // 입력: 없음
    // 출력: 저장되거나 저장할 것이 없으면 current state, 실패하면 원래 selection을 유지한 오류
    [[nodiscard]] EditorStateResult flushAutoSave();

    // 목적: 현재 선택 사진의 persisted 또는 session baseline 대비 dirty 여부 계산
    // 입력: 없음
    // 출력: baseline과 현재 params가 다르면 true
    [[nodiscard]] bool isDirty() const;

    // 목적: stable catalog identity로 editor-session history key 구성
    // 입력: 없음
    // 출력: 현재 catalog selection의 session history key 또는 선택이 없으면 빈 문자열
    [[nodiscard]] QString currentHistoryKey() const;

    PreviewOrchestrator* m_previewOrchestrator{nullptr};
    CatalogOrchestrator* m_catalogOrchestrator{nullptr};
    history::DevelopHistory m_developHistory;
    // 목적: public snapshot에 committed/draft/projection과 capability를 한 상태에서 투영
    // 입력: snapshot: 기존 global snapshot
    // 출력: aggregate recipe fields 갱신
    void populateRecipeSnapshot(client::EditorSnapshot& snapshot) const;

    // 목적: latest accepted Final의 exact source metadata를 검증하고 projection 발급
    // 입력: result: 이미 current identity 검증을 통과한 frame
    // 출력: source-fixed/canonical projection과 snapshot invalidation
    void acceptMaskProjection(const PreviewResult& result);

    // 목적: source/geometry가 바뀐 projection을 폐기하고 active draft 무효화
    // 입력: 없음
    // 출력: stale commit을 거절할 상태
    void resetMaskProjection();

    // 목적: source verification transition을 mask basis와 대조
    // 입력: photo: 새 verified 또는 unavailable source record
    // 출력: 동일 basis 유지 또는 명시적 draft invalidation
    void updateMaskSourceBinding(const catalog::CatalogPhotoRecord& photo);

    // 목적: recipe command의 expected identity와 충돌 상태 검증
    // 입력: target: photo/content identity
    // 출력: 오류 또는 빈 값
    [[nodiscard]] std::optional<client::ClientError> validateRecipeTarget(
        const client::EditorRecipeCommandTarget& target) const;

    // 목적: 검증된 document 변경을 history/Preview/autosave에 한 번 반영
    // 입력: recipe: 새 전체 recipe
    // 출력: no-op 또는 변경 snapshot
    [[nodiscard]] client::EditorResult applyRecipeChange(const types::DevelopRecipe& recipe);

    // 목적: committed 또는 active draft의 source-fixed document 조회
    // 입력: 없음
    // 출력: immutable request copy에 사용할 document
    [[nodiscard]] const types::LocalMaskDocument& previewLocalMasks() const;

    // 목적: 보정 Preview의 local recipe/draft identity 캡처
    // 입력: request: params와 geometry가 정해진 request
    // 출력: source-fixed document와 transient identity 설정
    void captureMaskPreviewRequest(PreviewRequest& request);

    // 목적: 현재 source와 session의 read context를 필요할 때 새 token으로 캡처
    // 입력: 없음
    // 출력: owner-issued immutable context 또는 token 소진 시 unbound 값
    [[nodiscard]] std::optional<PreviewSourceReadContext> captureSourceReadContext();

    // 목적: 결과가 요청 당시와 현재의 같은 source read context인지 검증
    // 입력: worker result
    // 출력: 현재 source/session read에 속하면 true
    [[nodiscard]] bool isCurrentSourceRead(const PreviewResult& result) const;

    // 목적: 늦은 frame의 local committed/draft identity 검사
    // 입력: photo: worker가 echo한 immutable identity
    // 출력: 현재 local content와 정확히 일치하면 true
    [[nodiscard]] bool isCurrentMaskContent(const PhotoSnapshot& photo) const;

    struct LocalMaskEditState
    {
        client::LocalMaskDraftSnapshot snapshot;
        types::LocalMaskDocument document;
        types::RightAngleRotation rotation{types::RightAngleRotation::None};
    };

    QHash<QString, types::DevelopRecipe> m_sessionBaselines;
    QHash<QString, types::DevelopRevision> m_persistedRevisions;
    QTimer m_previewDebounceTimer;
    QTimer m_previewResizeDebounceTimer;
    QTimer m_interactiveThrottleTimer;
    QTimer m_autoSaveTimer;
    std::optional<types::PhotoId> m_currentCatalogPhotoId;
    QString m_currentCatalogIdentity;
    std::optional<catalog::SourceBindingState> m_currentSourceState;
    types::FileDescriptor m_currentSource;
    types::DevelopRecipe m_currentRecipe;
    types::SourceFingerprint m_currentFingerprint;
    std::optional<PreviewSourceReadContext> m_sourceReadContext;
    std::uint64_t m_nextSourceReadToken{0};
    std::optional<client::EditorMaskProjection> m_maskProjection;
    std::optional<LocalMaskEditState> m_localMaskEdit;
    std::uint64_t m_nextMaskToken{0};
    bool m_localMaskProcessingAvailable{false};
    QSize m_previewTargetSize;
    PreviewProgression m_previewProgression{PreviewProgression::Progressive};
    PreviewRenderMode m_previewRenderMode{PreviewRenderMode::Final};
    types::RequestId m_activePreviewRequestId{0};
    types::RequestId m_comparisonRequestId{0};
    types::DevelopRevision m_comparisonCapturedRevision{0};
    types::PreviewSequence m_comparisonCapturedSequence{0};
    QString m_comparisonSessionKey;
    QString m_comparisonSourcePath;
    QSize m_comparisonTargetSize;
    bool m_comparisonEnabled{false};
    types::RequestId m_cropEditingRequestId{0};
    types::DevelopRevision m_cropEditingCapturedRevision{0};
    types::PreviewSequence m_cropEditingCapturedSequence{0};
    QString m_cropEditingSessionKey;
    QString m_cropEditingSourcePath;
    QSize m_cropEditingTargetSize;
    bool m_cropEditingEnabled{false};
    bool m_editableSourceEnabled{false};
    types::RequestId m_currentFinalPreviewRequestId{0};
    QSize m_currentFinalSourceSize;
    types::RequestId m_detailRequestId{0};
    types::RequestId m_detailSourceFrameRequestId{0};
    client::PreviewSourceRegion m_detailRegion;
    types::DevelopRevision m_detailCapturedRevision{0};
    types::PreviewSequence m_detailCapturedSequence{0};
    QString m_detailSessionKey;
    QString m_detailSourcePath;
    bool m_detailEnabled{false};
    types::PreviewSequence m_previewSequence{0};
    bool m_editInProgress{false};
    bool m_editPreviewChanged{false};
    bool m_interactivePreviewPending{false};
    bool m_sourceProcessingAllowed{false};
    SourceResolutionCapabilities m_sourceResolution;
    client::EditorPersistenceMode m_persistenceMode{client::EditorPersistenceMode::ExplicitOnly};
    client::EditorPersistenceState m_persistenceState{client::EditorPersistenceState::Clean};
    std::optional<client::ClientError> m_persistenceError;
};

}  // namespace flexraw::core::orchestration

Q_DECLARE_METATYPE(flexraw::core::client::PreviewCapturedContext)
Q_DECLARE_METATYPE(flexraw::core::client::PreviewWarning)
Q_DECLARE_METATYPE(flexraw::core::client::PreviewTerminal)
