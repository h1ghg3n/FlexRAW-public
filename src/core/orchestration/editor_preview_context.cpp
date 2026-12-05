#include <algorithm>
#include <limits>

#include "client_error_projection.h"
#include "editor_orchestrator.h"
#include "geometry_processing.h"
#include "local_mask_document.h"
#include "preview_context.h"
#include "preview_orchestrator.h"

namespace flexraw::core::orchestration
{
namespace
{

// 목적: 네 concrete stream의 bounded slot 선택
// 입력: caller가 유효성을 확인한 role
// 출력: 0..3 index
[[nodiscard]] constexpr std::size_t roleSlot(client::PreviewFrameRole role) noexcept
{
    return static_cast<std::size_t>(role);
}

// 목적: mandatory verified Raster의 projection 누락을 legacy 성공으로 낮추지 않음
// 입력: request에서 캡처한 요구와 완성 frame
// 출력: 필요한 projection이 없으면 typed failure
[[nodiscard]] std::optional<types::CoreError> missingRequiredRasterProjection(bool required,
                                                                              const PreviewResult& result)
{
    if (required && !result.frameProjection)
    {
        return types::CoreError{types::ErrorCode::Conflict,
                                QStringLiteral("Verified Raster projection is unavailable.")};
    }
    return std::nullopt;
}

// 목적: 검증한 source proof로 source-fixed basis를 조립
// 입력: B2a read evidence와 validated sampling geometry
// 출력: source basis 또는 shape 검증 실패
[[nodiscard]] std::optional<types::LocalMaskSourceBasis> sourceBasis(const PreviewResult& result,
                                                                     const PreviewEditableSourceGeometry& geometry)
{
    if (!result.sourceBinding || !types::hasSourceContentHash(result.sourceBinding->fingerprint))
    {
        return std::nullopt;
    }
    const auto& fingerprint = result.sourceBinding->fingerprint;
    types::LocalMaskSourceBasis basis;
    basis.sizeBytes = fingerprint.sizeBytes;
    basis.modifiedAtMs = fingerprint.modifiedAtMs;
    basis.sha256.emplace();
    std::copy_n(reinterpret_cast<const std::uint8_t*>(fingerprint.sha256.constData()), 32, basis.sha256->begin());
    basis.width = geometry.orientedFullGeometry.width;
    basis.height = geometry.orientedFullGeometry.height;
    basis.orientation = geometry.sourceOrientation;
    return types::isValidLocalMaskSourceBasis(basis) ? std::optional{basis} : std::nullopt;
}

// 목적: 같은 bytes/geometry의 정상 relink를 projection 기준으로 비교
// 입력: 두 verified basis
// 출력: timestamp와 무관하게 같은 source geometry이면 true
[[nodiscard]] bool sameBasis(const types::LocalMaskSourceBasis& first, const types::LocalMaskSourceBasis& second)
{
    return first.sha256 == second.sha256 && first.sizeBytes == second.sizeBytes && first.width == second.width &&
           first.height == second.height && first.orientation == second.orientation;
}

}  // namespace

// 목적: role별 active request context 조회
// 입력: concrete role
// 출력: 현재 processing context 또는 빈 값
std::optional<client::PreviewCapturedContext> EditorOrchestrator::activePreviewContext(
    client::PreviewFrameRole role) const
{
    return client::isValidPreviewFrameRole(role) ? m_activePreviewContexts[roleSlot(role)] : std::nullopt;
}

// 목적: processing terminal 뒤에도 마지막 accepted pixel identity 조회
// 입력: concrete role
// 출력: 마지막 accepted context 또는 빈 값
std::optional<client::PreviewCapturedContext> EditorOrchestrator::acceptedPreviewContext(
    client::PreviewFrameRole role) const
{
    return client::isValidPreviewFrameRole(role) ? m_acceptedPreviewContexts[roleSlot(role)] : std::nullopt;
}

// 목적: 현재 read identity를 neutral token으로 조회
// 입력: 없음
// 출력: token 또는 미발급 0
client::PreviewSourceBindingToken EditorOrchestrator::previewSourceBindingToken() const noexcept
{
    return {m_sourceReadContext ? m_sourceReadContext->bindingToken : 0};
}

// 목적: source/content/draft가 여전히 같은 retained exact parent 조회
// 입력: Normal 또는 EditableTool role
// 출력: 현재 detail에 사용할 parent 또는 빈 값
std::optional<client::PreviewExactDetailParent> EditorOrchestrator::previewExactDetailParent(
    client::PreviewFrameRole role) const
{
    const auto parent = role == client::PreviewFrameRole::Normal         ? m_normalFinalParent
                        : role == client::PreviewFrameRole::EditableTool ? m_editableFinalParent
                                                                         : std::nullopt;
    if (role == client::PreviewFrameRole::EditableTool && !m_cropEditingEnabled && !m_editableSourceEnabled)
    {
        return std::nullopt;
    }
    if (!parent || parent->context.sourceBindingToken != previewSourceBindingToken())
    {
        return std::nullopt;
    }
    const auto current = editorSnapshot();
    const auto draft = current.localMaskDraft && !current.localMaskDraft->invalidated
                           ? std::optional{client::PreviewDraftIdentity{current.localMaskDraft->sessionId,
                                                                        current.localMaskDraft->draftRevision}}
                           : std::nullopt;
    return parent->context.photoId == current.photoId && parent->context.contentRevision == current.contentRevision &&
                   parent->context.draftIdentity == draft
               ? parent
               : std::nullopt;
}

// 목적: accepted request 자체에서 context와 effective geometry를 캡처
// 입력: immutable request와 accepted identity
// 출력: bounded active slot 저장과 typed started
void EditorOrchestrator::recordPreviewContext(const PreviewRequest& request, types::RequestId requestId)
{
    if (requestId == 0 || !client::isValidPreviewFrameRole(request.role))
    {
        return;
    }
    const auto context = capturePreviewContext(request, requestId);
    m_activePreviewContexts[roleSlot(request.role)] = context;
    m_previewGeometryCaptures[roleSlot(request.role)] = PreviewGeometryCapture{
        request.params.crop, request.params.rightAngleRotation, request.requireVerifiedRasterSource};
    emit previewCapturedStarted(context);
}

// 목적: submit 전 failure도 current snapshot fallback 없이 전달
// 입력: 원래 request와 error
// 출력: ID 0 context 및 typed terminal
client::PreviewCapturedContext EditorOrchestrator::reportPreviewSubmissionFailure(const PreviewRequest& request,
                                                                                  const types::CoreError& error)
{
    const auto context = capturePreviewContext(request, 0);
    emit previewCapturedTerminal({std::nullopt,
                                  context.photoId,
                                  context.contentRevision.develop,
                                  context.previewSequence,
                                  client::PreviewTerminalState::Failed,
                                  toClientError(error),
                                  context});
    return context;
}

// 목적: 같은 accepted request에만 정확히 한 typed terminal 발행
// 입력: role/ID/terminal state와 optional error
// 출력: active slot 정리; accepted frame과 parent는 유지
void EditorOrchestrator::finishPreviewContext(client::PreviewFrameRole role,
                                              types::RequestId requestId,
                                              client::PreviewTerminalState state,
                                              std::optional<types::CoreError> error)
{
    const auto context = activePreviewContext(role);
    if (!context || context->requestId.value != requestId)
    {
        return;
    }
    m_activePreviewContexts[roleSlot(role)].reset();
    const auto clientError = error ? std::optional{toClientError(*error)} : std::nullopt;
    emit previewCapturedTerminal({context->requestId,
                                  context->photoId,
                                  context->contentRevision.develop,
                                  context->previewSequence,
                                  state,
                                  clientError,
                                  context});
}

// 목적: warning을 원래 request의 context로만 전달
// 입력: immutable worker issue
// 출력: known role/context warning 또는 stale 무시
void EditorOrchestrator::publishCapturedWarning(const PreviewIssue& issue)
{
    if (!issue.capturedContext || activePreviewContext(issue.capturedContext->role) != issue.capturedContext)
    {
        return;
    }
    const auto& context = *issue.capturedContext;
    emit previewCapturedWarning({context.requestId,
                                 context.photoId,
                                 context.contentRevision.develop,
                                 context.previewSequence,
                                 toClientError(issue.error),
                                 context});
}

// 목적: frame이 같은 concrete role의 immutable accepted 요청에 속하는지 검사
// 입력: worker result와 expected role
// 출력: captured identity 전체가 같으면 true
bool EditorOrchestrator::isCurrentPreviewContext(const PreviewResult& result, client::PreviewFrameRole role) const
{
    return result.capturedContext && result.capturedContext->role == role &&
           activePreviewContext(role) == result.capturedContext;
}

// 목적: captured geometry와 실제 sampling/source evidence를 일치시켜 public projection 발급
// 입력: worker frame과 expected role
// 출력: 오류 또는 검증한 optional projection
std::optional<types::CoreError> EditorOrchestrator::preparePreviewProjection(PreviewResult& result,
                                                                             client::PreviewFrameRole role)
{
    if (!isCurrentPreviewContext(result, role))
    {
        return types::CoreError{types::ErrorCode::Conflict, QStringLiteral("Preview captured context is stale.")};
    }
    result.frameProjection.reset();
    const auto capture = m_previewGeometryCaptures[roleSlot(role)];
    if (!capture)
    {
        return types::CoreError{types::ErrorCode::InvalidArgument,
                                QStringLiteral("Preview request geometry capture is unavailable.")};
    }
    const bool requireVerifiedRaster = capture->requireVerifiedRasterSource;
    if (result.samplingGeometry && result.editableSourceGeometry &&
        result.samplingGeometry != result.editableSourceGeometry)
    {
        return types::CoreError{types::ErrorCode::InvalidArgument, QStringLiteral("Preview geometry proofs disagree.")};
    }
    const auto metadata = result.samplingGeometry ? result.samplingGeometry : result.editableSourceGeometry;
    if (!metadata)
    {
        if (result.exactParent || requireVerifiedRaster)
        {
            return types::CoreError{types::ErrorCode::InvalidArgument,
                                    QStringLiteral("Exact Preview requires source geometry proof.")};
        }
        if (role == client::PreviewFrameRole::Normal)
        {
            acceptMaskProjection(result);
        }
        return std::nullopt;
    }
    if (result.image.isNull())
    {
        return types::CoreError{types::ErrorCode::InvalidArgument,
                                QStringLiteral("Preview frame geometry is unavailable.")};
    }
    const auto full = geometry::resolveRightAngleOutputSize(
        metadata->orientedFullGeometry.width, metadata->orientedFullGeometry.height, capture->rotation);
    if (full.hasError() || full.value().width > static_cast<std::uint32_t>(std::numeric_limits<int>::max()) ||
        full.value().height > static_cast<std::uint32_t>(std::numeric_limits<int>::max()) ||
        metadata->userRotation != capture->rotation || metadata->canonicalFullGeometry != full.value())
    {
        return types::CoreError{types::ErrorCode::InvalidArgument,
                                QStringLiteral("Preview canonical geometry is invalid.")};
    }
    const auto plan = geometry::resolveGeometryPlan(full.value().width, full.value().height, capture->crop, 0);
    if (plan.hasError())
    {
        return types::CoreError{types::ErrorCode::InvalidArgument,
                                QStringLiteral("Preview captured crop geometry is invalid.")};
    }
    auto expected = plan.value().developRegion;
    if (role == client::PreviewFrameRole::Detail)
    {
        const auto& region = m_detailRegion;
        if (region.width == 0 || region.height == 0 || region.x >= expected.width || region.y >= expected.height ||
            region.width > expected.width - region.x || region.height > expected.height - region.y ||
            result.image.size() != QSize{static_cast<int>(region.width), static_cast<int>(region.height)} ||
            result.exactParent != m_detailExactParent)
        {
            return types::CoreError{types::ErrorCode::InvalidArgument,
                                    QStringLiteral("Preview detail geometry is invalid.")};
        }
        expected = {expected.x + region.x, expected.y + region.y, region.width, region.height};
    }
    if (metadata->frameRegion != expected || !result.sourceSize ||
        *result.sourceSize != QSize{static_cast<int>(plan.value().developRegion.width),
                                    static_cast<int>(plan.value().developRegion.height)} ||
        metadata->sourceOrientation < 1 || metadata->sourceOrientation > 8)
    {
        return types::CoreError{types::ErrorCode::InvalidArgument,
                                QStringLiteral("Preview exact source region is invalid.")};
    }
    const bool verified = isCurrentSourceRead(result) && result.sourceReadContext &&
                          result.sourceReadContext->binding &&
                          result.sourceBinding == result.sourceReadContext->binding;
    if (!verified || result.tier != PreviewTier::Standard)
    {
        if (result.exactParent || requireVerifiedRaster)
        {
            return types::CoreError{types::ErrorCode::Conflict,
                                    QStringLiteral("Exact detail source binding is unavailable.")};
        }
        return std::nullopt;
    }
    const auto basis = sourceBasis(result, *metadata);
    if (!basis)
    {
        return types::CoreError{types::ErrorCode::InvalidArgument, QStringLiteral("Preview source basis is invalid.")};
    }
    if (role == client::PreviewFrameRole::Detail)
    {
        const auto parent =
            m_detailExactParent ? m_detailExactParent : previewExactDetailParent(client::PreviewFrameRole::Normal);
        if (parent && parent->context.requestId.value == m_detailSourceFrameRequestId &&
            parent->context.contentRevision == result.capturedContext->contentRevision &&
            parent->context.draftIdentity == result.capturedContext->draftIdentity &&
            parent->context.sourceBindingToken == result.capturedContext->sourceBindingToken)
        {
            result.frameProjection =
                client::PreviewFrameProjection{parent->projection.projectionId, full.value(), expected};
        }
        return missingRequiredRasterProjection(requireVerifiedRaster, result);
    }
    if (role == client::PreviewFrameRole::Before)
    {
        if (!m_beforeProjection || !m_beforeProjectionBasis || !sameBasis(*m_beforeProjectionBasis, *basis) ||
            m_beforeProjection->canonicalFullGeometry != full.value() ||
            m_beforeProjection->canonicalRegion != expected)
        {
            if (m_nextMaskToken == std::numeric_limits<std::uint64_t>::max())
            {
                return types::CoreError{types::ErrorCode::Conflict,
                                        QStringLiteral("Preview projection identity is exhausted.")};
            }
            m_beforeProjectionBasis = basis;
            m_beforeProjection = client::PreviewFrameProjection{++m_nextMaskToken, full.value(), expected};
        }
        result.frameProjection = m_beforeProjection;
        return std::nullopt;
    }
    result.editableSourceGeometry = metadata;
    acceptMaskProjection(result);
    if (m_maskProjection && sameBasis(m_maskProjection->sourceBasis, *basis) &&
        m_maskProjection->userRotation == capture->rotation && m_maskProjection->canonicalFullGeometry == full.value())
    {
        result.frameProjection = client::PreviewFrameProjection{m_maskProjection->projectionId, full.value(), expected};
    }
    return missingRequiredRasterProjection(requireVerifiedRaster, result);
}

// 목적: 검증된 frame을 role별로 전달하고 Final parent를 processing보다 오래 보존
// 입력: accepted worker result와 role
// 출력: validated frame 또는 matching failure
void EditorOrchestrator::publishProjectedPreview(const PreviewResult& result, client::PreviewFrameRole role)
{
    PreviewResult projected = result;
    const auto error = preparePreviewProjection(projected, role);
    if (error)
    {
        const PreviewIssue issue{
            result.requestId, result.photo, result.sourcePath, result.previewSequence, *error, result.capturedContext};
        switch (role)
        {
        case client::PreviewFrameRole::Normal:
            m_activePreviewRequestId = 0;
            m_currentFinalPreviewRequestId = 0;
            m_currentFinalSourceSize = {};
            finishPreviewContext(role, result.requestId, client::PreviewTerminalState::Failed, error);
            emit previewFailed(issue);
            break;
        case client::PreviewFrameRole::Before:
            m_comparisonRequestId = 0;
            m_comparisonEnabled = false;
            finishPreviewContext(role, result.requestId, client::PreviewTerminalState::Failed, error);
            emit previewComparisonFailed(issue);
            emit previewComparisonStateChanged();
            break;
        case client::PreviewFrameRole::EditableTool:
        {
            const bool cropConsumer = m_cropEditingEnabled;
            m_cropEditingRequestId = 0;
            m_cropEditingEnabled = false;
            clearEditableSourceMetadata(false);
            finishPreviewContext(role, result.requestId, client::PreviewTerminalState::Failed, error);
            if (cropConsumer)
            {
                emit previewCropEditingFailed(issue);
                emit previewCropEditingStateChanged();
            }
            break;
        }
        case client::PreviewFrameRole::Detail:
            m_detailRequestId = 0;
            m_detailEnabled = false;
            m_detailExactParent.reset();
            finishPreviewContext(role, result.requestId, client::PreviewTerminalState::Failed, error);
            emit previewDetailFailed(issue);
            emit previewDetailStateChanged();
            break;
        }
        (void)m_previewOrchestrator->cancelPreview(result.requestId);
        return;
    }
    if ((role == client::PreviewFrameRole::Normal && !isCurrentPreview(result)) ||
        (role == client::PreviewFrameRole::Before && !isCurrentComparison(result)) ||
        (role == client::PreviewFrameRole::EditableTool && !isCurrentCropEditing(result)) ||
        (role == client::PreviewFrameRole::Detail && !isCurrentDetail(result)))
    {
        return;
    }
    m_acceptedPreviewContexts[roleSlot(role)] = projected.capturedContext;
    if (projected.tier == PreviewTier::Standard && projected.renderMode == PreviewRenderMode::Final &&
        (role == client::PreviewFrameRole::Normal || role == client::PreviewFrameRole::EditableTool))
    {
        auto& retained = role == client::PreviewFrameRole::Normal ? m_normalFinalParent : m_editableFinalParent;
        const auto next = projected.frameProjection ? std::optional{client::PreviewExactDetailParent{
                                                          *projected.capturedContext, *projected.frameProjection}}
                                                    : std::nullopt;
        if (m_detailExactParent && m_detailExactParent->context.role == role && retained != next)
        {
            clearPreviewDetail();
        }
        retained = next;
        m_finalPreviewRequiresVerifiedRasterSource[roleSlot(role)] =
            m_previewGeometryCaptures[roleSlot(role)]->requireVerifiedRasterSource;
    }
    switch (role)
    {
    case client::PreviewFrameRole::Normal:
        emit previewUpdated(projected);
        break;
    case client::PreviewFrameRole::Before:
        emit previewComparisonUpdated(projected);
        break;
    case client::PreviewFrameRole::EditableTool:
        emit previewEditableSourceUpdated(projected);
        if (m_cropEditingEnabled)
        {
            emit previewCropEditingUpdated(projected);
        }
        break;
    case client::PreviewFrameRole::Detail:
        emit previewDetailUpdated(projected);
        break;
    }
}

}  // namespace flexraw::core::orchestration
