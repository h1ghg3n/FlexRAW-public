#include "client_error_projection.h"
#include "editor_orchestrator.h"
#include "preview_context.h"
#include "preview_orchestrator.h"

namespace flexraw::core::orchestration
{

// 목적: 단일 uncropped request의 immutable input과 backing identity 기록
// 입력: caller가 만든 full-frame effective request
// 출력: accepted identity 또는 submit error
PreviewSubmissionResult EditorOrchestrator::submitEditableSourceRequest(PreviewRequest& request)
{
    captureMaskPreviewRequest(request);
    request.role = client::PreviewFrameRole::EditableTool;
    const auto submitted = m_previewOrchestrator->submitPreview(request);
    if (submitted.hasError())
    {
        return submitted;
    }
    m_cropEditingRequestId = submitted.value();
    m_cropEditingCapturedRevision = request.photo.developRevision;
    m_cropEditingCapturedSequence = request.previewSequence;
    m_cropEditingSessionKey = request.sourceReadContext ? request.sourceReadContext->sessionKey : currentHistoryKey();
    m_cropEditingSourcePath = request.source.path;
    m_cropEditingTargetSize = request.targetSize;
    return submitted;
}

// 목적: consumer flags를 유지하며 이전 source processing만 취소
// 입력: 없음
// 출력: 이전 context의 terminal; source buffer를 복사하지 않음
void EditorOrchestrator::cancelEditableSourceRequest()
{
    const auto requestId = m_cropEditingRequestId;
    m_cropEditingRequestId = 0;
    if (requestId != 0)
    {
        (void)m_previewOrchestrator->cancelPreview(requestId);
        finishPreviewContext(
            client::PreviewFrameRole::EditableTool, requestId, client::PreviewTerminalState::Cancelled);
        if (m_cropEditingEnabled)
        {
            emit previewCropEditingCancelled(requestId);
        }
    }
}

// 목적: viewport 교체의 pixel 대기와 tool 종료를 분리
// 입력: 없음
// 출력: consumer flags를 유지한 old parent 폐기와 captured cancellation
void EditorOrchestrator::invalidateEditableSourceForViewport()
{
    if (!m_cropEditingEnabled && !m_editableSourceEnabled && m_cropEditingRequestId == 0 &&
        !acceptedPreviewContext(client::PreviewFrameRole::EditableTool))
    {
        return;
    }
    clearEditableSourceMetadata(m_editableSourceEnabled);
    cancelEditableSourceRequest();
    emit previewCropEditingStateChanged();
}

// 목적: Crop과 같은 source owner를 독립 consumer로 활성화 또는 해제
// 입력: enable choice
// 출력: 이 consumer의 요청 상태와 immutable active context
client::PreviewEditableSourceResult EditorOrchestrator::setPreviewEditableSource(
    const client::SetPreviewEditableSourceCommand& command)
{
    if (!command.enabled)
    {
        m_editableSourceEnabled = false;
        if (!m_cropEditingEnabled)
        {
            clearPreviewCropEditing();
        }
        emit previewEditableSourceStateChanged();
        return client::PreviewEditableSourceResult::success(previewEditableSourceState());
    }
    const auto current = state();
    if (!current.hasSelection || !current.sourceProcessingAllowed || m_currentSource.path.isEmpty() ||
        m_previewTargetSize.width() <= 0 || m_previewTargetSize.height() <= 0)
    {
        return client::PreviewEditableSourceResult::failure(
            {client::ClientErrorCode::Conflict, "Editable source requires a selected source and Preview viewport."});
    }
    auto effectiveParams = current.params;
    effectiveParams.crop = {};
    PreviewRequest request{current.photo,
                           current.source,
                           m_previewTargetSize,
                           effectiveParams,
                           m_previewSequence,
                           PreviewProgression::FinalOnly,
                           PreviewRenderMode::Final};
    request.requireVerifiedRasterSource =
        m_localMaskProcessingAvailable && current.source.kind == types::SupportedFileKind::RasterImage;
    captureMaskPreviewRequest(request);
    request.role = client::PreviewFrameRole::EditableTool;
    const auto desired = capturePreviewContext(request, 0);
    auto existing = activePreviewContext(client::PreviewFrameRole::EditableTool);
    if (!existing)
    {
        existing = acceptedPreviewContext(client::PreviewFrameRole::EditableTool);
    }
    const auto capture = m_previewGeometryCaptures[static_cast<std::size_t>(client::PreviewFrameRole::EditableTool)];
    const bool verifiedBacking = capture && capture->requireVerifiedRasterSource;
    if ((m_cropEditingEnabled || m_editableSourceEnabled) && existing && existing->photoId == desired.photoId &&
        existing->sourceBindingToken == desired.sourceBindingToken &&
        existing->contentRevision == desired.contentRevision && existing->draftIdentity == desired.draftIdentity &&
        m_cropEditingTargetSize == m_previewTargetSize && (!request.requireVerifiedRasterSource || verifiedBacking))
    {
        m_editableSourceEnabled = true;
        emit previewEditableSourceStateChanged();
        return client::PreviewEditableSourceResult::success(previewEditableSourceState());
    }
    if (existing && request.requireVerifiedRasterSource && !verifiedBacking)
    {
        clearEditableSourceMetadata(m_editableSourceEnabled);
        if (m_cropEditingEnabled)
        {
            emit previewCropEditingStateChanged();
        }
    }
    cancelEditableSourceRequest();
    const auto submitted = submitEditableSourceRequest(request);
    if (submitted.hasError())
    {
        m_editableSourceEnabled = false;
        (void)reportPreviewSubmissionFailure(request, submitted.error());
        emit previewEditableSourceStateChanged();
        return client::PreviewEditableSourceResult::failure(toClientError(submitted.error()));
    }
    m_editableSourceEnabled = true;
    recordPreviewContext(request, submitted.value());
    emit previewEditableSourceStateChanged();
    if (m_cropEditingEnabled)
    {
        emit previewCropEditingStateChanged();
        emit previewCropEditingStarted(submitted.value());
    }
    return client::PreviewEditableSourceResult::success(previewEditableSourceState());
}

// 목적: 새 consumer의 enable 상태를 legacy Crop과 섞지 않고 조회
// 입력: 없음
// 출력: 이 consumer에 속하는 active ID/context
client::PreviewEditableSourceCommandState EditorOrchestrator::previewEditableSourceState() const
{
    const auto active = m_editableSourceEnabled && m_cropEditingRequestId != 0
                            ? activePreviewContext(client::PreviewFrameRole::EditableTool)
                            : std::nullopt;
    return {m_editableSourceEnabled, active ? std::optional{active->requestId} : std::nullopt, active};
}

// 목적: normal update 뒤 활성 uncropped consumer의 동일 content/viewport 요청을 coalesce
// 입력: 없음
// 출력: 필요한 source refresh; 처리 authority는 기존 owner 유지
void EditorOrchestrator::refreshEditableSource()
{
    if (m_editableSourceEnabled)
    {
        (void)setPreviewEditableSource({true});
    }
    else if (m_cropEditingEnabled)
    {
        (void)setPreviewCropEditing({true});
    }
}

// 목적: source 종료와 same-basis relink pending 상태를 구분해 metadata 정리
// 입력: 독립 consumer 유지 여부
// 출력: retained parent/context 정리와 source state
void EditorOrchestrator::clearEditableSourceMetadata(bool keepConsumer)
{
    m_editableSourceEnabled = keepConsumer;
    m_editableFinalParent.reset();
    m_finalPreviewRequiresVerifiedRasterSource[static_cast<std::size_t>(client::PreviewFrameRole::EditableTool)] =
        false;
    m_acceptedPreviewContexts[static_cast<std::size_t>(client::PreviewFrameRole::EditableTool)].reset();
    emit previewEditableSourceStateChanged();
}

}  // namespace flexraw::core::orchestration
