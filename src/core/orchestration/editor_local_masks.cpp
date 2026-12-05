#include <algorithm>
#include <cmath>
#include <limits>
#include <set>

#include <QUuid>

#include "catalog_orchestrator.h"
#include "editor_orchestrator.h"
#include "geometry_processing.h"
#include "local_mask_document.h"
#include "local_mask_geometry.h"
#include "preview_source_binding.h"

namespace flexraw::core::orchestration
{
namespace
{

// 목적: local command의 진단 전용 실패 생성
// 입력: code와 technical message
// 출력: immutable client failure
client::EditorResult maskFailure(client::ClientErrorCode code, const char* message)
{
    return client::EditorResult::failure({code, message});
}

// 목적: stable mask ID로 source-fixed 목록의 index 조회
// 입력: document와 ID
// 출력: index 또는 목록 길이
std::size_t maskIndex(const types::LocalMaskDocument& document, const types::LocalMaskId& id)
{
    const auto found =
        std::find_if(document.masks.begin(), document.masks.end(), [&](const auto& mask) { return mask.id == id; });
    return static_cast<std::size_t>(found - document.masks.begin());
}

// 목적: 저장 document 전체를 현재 canonical 좌표로 투영
// 입력: source-fixed document, oriented extent와 user rotation
// 출력: geometry만 투영된 document 또는 수치 오류 시 빈 값
std::optional<types::LocalMaskDocument> projectDocument(const types::LocalMaskDocument& document,
                                                        const types::LocalMaskSourceBasis& basis,
                                                        types::RightAngleRotation rotation)
{
    auto projected = document;
    for (auto& mask : projected.masks)
    {
        const auto geometry = geometry::projectLocalMaskGeometry(mask.geometry, basis.width, basis.height, rotation);
        if (geometry.hasError())
        {
            return std::nullopt;
        }
        mask.geometry = geometry.value();
    }
    return projected;
}

// 목적: persisted source basis와 현재 검증 fingerprint 비교
// 입력: basis, 현재 fingerprint
// 출력: metadata와 complete SHA-256 모두 일치하면 true
bool matchesFingerprint(const types::LocalMaskSourceBasis& basis, const types::SourceFingerprint& fingerprint)
{
    if (!basis.sha256.has_value() || !types::hasSourceContentHash(fingerprint) ||
        basis.sizeBytes != fingerprint.sizeBytes)
    {
        return false;
    }
    return std::equal(basis.sha256->begin(),
                      basis.sha256->end(),
                      reinterpret_cast<const std::uint8_t*>(fingerprint.sha256.constData()));
}

}  // namespace

// 목적: 기존 global snapshot에 aggregate recipe 상태를 투영
// 입력: snapshot
// 출력: local document/revision, draft, capability와 legacy 지원 상태
void EditorOrchestrator::populateRecipeSnapshot(client::EditorSnapshot& snapshot) const
{
    const auto key = currentHistoryKey();
    snapshot.sourceFixedLocalMasks = m_currentRecipe.localMasks;
    snapshot.contentRevision = {{m_developHistory.revision(key)}, {m_developHistory.localRevision(key)}};
    snapshot.maskProjection = m_maskProjection;
    if (snapshot.maskProjection.has_value())
    {
        const auto projected = projectDocument(
            m_currentRecipe.localMasks, m_maskProjection->sourceBasis, m_currentRecipe.params.rightAngleRotation);
        if (projected.has_value())
        {
            snapshot.maskProjection->projectedMasks = projected->masks;
        }
        else
        {
            snapshot.maskProjection.reset();
        }
    }
    snapshot.localMaskDraft = m_localMaskEdit.has_value() ? std::optional{m_localMaskEdit->snapshot} : std::nullopt;
    snapshot.legacyUndoSupported = m_developHistory.canUndoGlobal(key);
    snapshot.legacyRedoSupported = m_developHistory.canRedoGlobal(key);
    snapshot.anyEditActive = m_editInProgress || m_localMaskEdit.has_value();
    snapshot.localMaskMutationAvailable =
        m_localMaskProcessingAvailable && snapshot.maskProjection.has_value() && m_sourceProcessingAllowed;
    if (m_localMaskEdit.has_value())
    {
        snapshot.sourceResolution = {};
    }
    else if (!m_currentRecipe.localMasks.masks.empty())
    {
        snapshot.sourceResolution.canAcceptReplacement = false;
    }
    if (!m_currentRecipe.localMasks.masks.empty() && !m_localMaskProcessingAvailable)
    {
        snapshot.recipeProcessingError = {client::ClientErrorCode::UnsupportedFormat,
                                          "The current processing consumer does not support local masks."};
    }
}

// 목적: 실제 accepted Final metadata와 검증된 source를 묶어 projection 발급
// 입력: current Preview result
// 출력: 일관된 canonical snapshot 또는 잘못된 metadata의 projection 거절
void EditorOrchestrator::acceptMaskProjection(const PreviewResult& result)
{
    if (result.tier != PreviewTier::Standard || result.renderMode != PreviewRenderMode::Final)
    {
        return;
    }
    if (!result.editableSourceGeometry.has_value() || !isCurrentSourceRead(result) || !result.sourceReadContext ||
        !result.sourceReadContext->binding || result.sourceBinding != result.sourceReadContext->binding)
    {
        resetMaskProjection();
        emit editorSnapshotChanged();
        return;
    }
    const auto& metadata = *result.editableSourceGeometry;
    const auto size = geometry::resolveRightAngleOutputSize(metadata.orientedFullGeometry.width,
                                                            metadata.orientedFullGeometry.height,
                                                            m_currentRecipe.params.rightAngleRotation);
    const auto plan =
        size.hasValue()
            ? geometry::resolveGeometryPlan(size.value().width, size.value().height, m_currentRecipe.params.crop, 0)
            : geometry::GeometryPlanResult::failure(size.error());
    const bool editableTool =
        result.capturedContext && result.capturedContext->role == client::PreviewFrameRole::EditableTool;
    const auto expectedRegion = editableTool && size.hasValue()
                                    ? types::PixelRect{0, 0, size.value().width, size.value().height}
                                    : (plan.hasValue() ? plan.value().developRegion : types::PixelRect{});
    if (size.hasError() || plan.hasError() || metadata.userRotation != m_currentRecipe.params.rightAngleRotation ||
        metadata.canonicalFullGeometry != size.value() || metadata.frameRegion != expectedRegion)
    {
        resetMaskProjection();
        emit editorSnapshotChanged();
        return;
    }
    types::LocalMaskSourceBasis basis;
    const auto& fingerprint = result.sourceBinding->fingerprint;
    basis.sizeBytes = fingerprint.sizeBytes;
    basis.modifiedAtMs = fingerprint.modifiedAtMs;
    basis.sha256.emplace();
    std::copy_n(reinterpret_cast<const std::uint8_t*>(fingerprint.sha256.constData()), 32, basis.sha256->begin());
    basis.width = metadata.orientedFullGeometry.width;
    basis.height = metadata.orientedFullGeometry.height;
    basis.orientation = metadata.sourceOrientation;
    if (!types::isValidLocalMaskSourceBasis(basis))
    {
        resetMaskProjection();
        emit editorSnapshotChanged();
        return;
    }
    const auto storedBasis = m_currentRecipe.localMasks.sourceBasis.has_value() ? m_currentRecipe.localMasks.sourceBasis
                             : m_maskProjection.has_value() ? std::optional{m_maskProjection->sourceBasis}
                                                            : std::nullopt;
    if (storedBasis.has_value())
    {
        if (!matchesFingerprint(*storedBasis, fingerprint) || storedBasis->width != basis.width ||
            storedBasis->height != basis.height || storedBasis->orientation != basis.orientation)
        {
            resetMaskProjection();
            return;
        }
        // 동일 bytes의 정상 relink는 mtime이 달라도 원래 source-fixed basis를 유지합니다.
        basis = *storedBasis;
    }
    const auto projected = projectDocument(m_currentRecipe.localMasks, basis, metadata.userRotation);
    if (!projected.has_value())
    {
        resetMaskProjection();
        emit editorSnapshotChanged();
        return;
    }
    const bool sameProjection = m_maskProjection.has_value() && m_maskProjection->sourceBasis == basis &&
                                m_maskProjection->userRotation == metadata.userRotation &&
                                m_maskProjection->canonicalFullGeometry == metadata.canonicalFullGeometry &&
                                m_maskProjection->committedCropRegion == plan.value().developRegion;
    if (!sameProjection)
    {
        resetMaskProjection();
        if (m_nextMaskToken == std::numeric_limits<std::uint64_t>::max())
        {
            return;
        }
        m_maskProjection = client::EditorMaskProjection{++m_nextMaskToken,
                                                        {result.requestId},
                                                        basis,
                                                        metadata.userRotation,
                                                        metadata.canonicalFullGeometry,
                                                        plan.value().developRegion,
                                                        metadata.frameRegion,
                                                        projected->masks};
    }
    else
    {
        m_maskProjection->latestAcceptedFrameRequestId = {result.requestId};
        m_maskProjection->latestAcceptedFrameRegion = metadata.frameRegion;
    }
    emit editorSnapshotChanged();
}

// 목적: stale geometry commit을 막고 draft 무효화를 공개
// 입력: 없음
// 출력: projection 제거와 active draft invalidated 상태
void EditorOrchestrator::resetMaskProjection()
{
    m_maskProjection.reset();
    if (m_localMaskEdit.has_value())
    {
        m_localMaskEdit->snapshot.invalidated = true;
    }
}

// 목적: source binding 변화가 동일 검증 basis인지 확인
// 입력: 새 Catalog record
// 출력: 같은 source는 유지하고 나머지는 draft/projection 무효화
void EditorOrchestrator::updateMaskSourceBinding(const catalog::CatalogPhotoRecord& photo)
{
    if (!catalog::allowsSourceProcessing(photo.sourceState) ||
        (m_maskProjection.has_value() && !matchesFingerprint(m_maskProjection->sourceBasis, photo.fingerprint)))
    {
        resetMaskProjection();
    }
    m_currentFingerprint = photo.fingerprint;
}

// 목적: same-bytes relink만 독립 editable-source consumer 유지 대상으로 판정
// 입력: 새 Catalog record
// 출력: 현재 verified source-fixed basis와 같으면 true
bool EditorOrchestrator::canKeepEditableSource(const catalog::CatalogPhotoRecord& photo) const
{
    return m_editableSourceEnabled && m_maskProjection && photo.source &&
           photo.sourceState == catalog::SourceBindingState::Available &&
           matchesFingerprint(m_maskProjection->sourceBasis, photo.fingerprint);
}

// 목적: committed recipe mutation의 identity와 동시 tool 충돌 확인
// 입력: target
// 출력: typed 오류 또는 빈 값
std::optional<client::ClientError> EditorOrchestrator::validateRecipeTarget(
    const client::EditorRecipeCommandTarget& target) const
{
    if (!m_localMaskProcessingAvailable)
    {
        return client::ClientError{client::ClientErrorCode::UnsupportedFormat, "Local mask mutation is unavailable."};
    }
    const auto snapshot = editorSnapshot();
    if (!snapshot.hasSelection || target.photoId != snapshot.photoId ||
        target.expectedContentRevision != snapshot.contentRevision || !m_sourceProcessingAllowed || m_editInProgress ||
        m_localMaskEdit.has_value() || m_cropEditingEnabled || m_comparisonEnabled)
    {
        return client::ClientError{client::ClientErrorCode::Conflict, "Editor content or active tool changed."};
    }
    return std::nullopt;
}

// 목적: mask edit session을 생성하고 committed history와 분리
// 입력: current content/projection과 신규 kind 또는 기존 mask ID
// 출력: Runtime-issued draft snapshot
client::EditorResult EditorOrchestrator::beginLocalMaskEdit(const client::BeginLocalMaskEditCommand& command)
{
    if (const auto error = validateRecipeTarget(command.target); error.has_value())
    {
        return client::EditorResult::failure(*error);
    }
    if (!m_maskProjection.has_value() || command.projectionId == 0 ||
        command.projectionId != m_maskProjection->projectionId)
    {
        return maskFailure(client::ClientErrorCode::Conflict, "An accepted current canonical projection is required.");
    }
    if (m_nextMaskToken == std::numeric_limits<std::uint64_t>::max())
    {
        return maskFailure(client::ClientErrorCode::Conflict, "Editor mask token capacity is exhausted.");
    }
    auto document = m_currentRecipe.localMasks;
    types::LocalExposureMask selected;
    const bool creating = !command.maskId.has_value();
    if (creating)
    {
        if (command.kind != client::NewLocalMaskKind::LinearGradient &&
            command.kind != client::NewLocalMaskKind::RadialGradient)
        {
            return maskFailure(client::ClientErrorCode::InvalidArgument, "Unknown local mask kind.");
        }
        const auto uuid = QUuid::createUuid().toRfc4122();
        std::copy_n(reinterpret_cast<const std::uint8_t*>(uuid.constData()), 16, selected.id.bytes.begin());
        if (command.kind == client::NewLocalMaskKind::RadialGradient)
        {
            selected.geometry = types::RadialGradientMask{};
        }
        document.sourceBasis = m_maskProjection->sourceBasis;
        document.masks.push_back(selected);
    }
    else
    {
        const auto index = maskIndex(document, *command.maskId);
        if (index == document.masks.size())
        {
            return maskFailure(client::ClientErrorCode::NotFound, "Local mask does not exist.");
        }
        selected = document.masks[index];
    }
    const auto projected = geometry::projectLocalMaskGeometry(selected.geometry,
                                                              m_maskProjection->sourceBasis.width,
                                                              m_maskProjection->sourceBasis.height,
                                                              m_currentRecipe.params.rightAngleRotation);
    if (projected.hasError())
    {
        return maskFailure(client::ClientErrorCode::InvalidArgument, "Mask geometry cannot be projected.");
    }
    selected.geometry = projected.value();
    m_localMaskEdit = LocalMaskEditState{
        {++m_nextMaskToken, 0, command.target.expectedContentRevision, command.projectionId, selected, creating, false},
        std::move(document),
        m_currentRecipe.params.rightAngleRotation};
    m_autoSaveTimer.stop();
    emit editorSnapshotChanged();
    return client::EditorResult::success(editorSnapshot());
}

// 목적: 최신 draft의 feature-scoped patch를 검증하고 원자 반영
// 입력: active session/draft/projection identity, optional geometry/EV
// 출력: 갱신된 draft 또는 상태 불변 오류
client::EditorResult EditorOrchestrator::updateLocalMaskDraft(const client::UpdateLocalMaskDraftCommand& command)
{
    if (!m_localMaskEdit.has_value() || m_localMaskEdit->snapshot.invalidated ||
        command.sessionId != m_localMaskEdit->snapshot.sessionId ||
        command.expectedDraftRevision != m_localMaskEdit->snapshot.draftRevision ||
        command.projectionId != m_localMaskEdit->snapshot.projectionId || !m_maskProjection.has_value())
    {
        return maskFailure(client::ClientErrorCode::Conflict, "Local mask draft identity is stale.");
    }
    auto next = *m_localMaskEdit;
    const auto index = maskIndex(next.document, next.snapshot.projectedMask.id);
    auto& stored = next.document.masks[index];
    if (command.geometry.has_value() && *command.geometry != next.snapshot.projectedMask.geometry)
    {
        const auto geometry = geometry::unprojectLocalMaskGeometry(*command.geometry,
                                                                   m_maskProjection->sourceBasis.width,
                                                                   m_maskProjection->sourceBasis.height,
                                                                   next.rotation);
        if (geometry.hasError())
        {
            return maskFailure(client::ClientErrorCode::InvalidArgument, "Invalid canonical mask geometry.");
        }
        stored.geometry = geometry.value();
        next.snapshot.projectedMask.geometry = *command.geometry;
    }
    if (command.exposureEv.has_value())
    {
        stored.exposureEv = *command.exposureEv;
        next.snapshot.projectedMask.exposureEv = *command.exposureEv;
    }
    if (develop::findLocalMaskDocumentValidationIssue(next.document).has_value())
    {
        return maskFailure(client::ClientErrorCode::InvalidArgument, "Invalid local mask draft.");
    }
    if (next.document == m_localMaskEdit->document)
    {
        return client::EditorResult::success(editorSnapshot());
    }
    if (next.snapshot.draftRevision == std::numeric_limits<std::uint64_t>::max())
    {
        return maskFailure(client::ClientErrorCode::Conflict, "Draft revision capacity is exhausted.");
    }
    ++next.snapshot.draftRevision;
    m_localMaskEdit = std::move(next);
    scheduleInteractivePreview(m_previewTargetSize);
    publishStateChanged();
    return client::EditorResult::success(editorSnapshot());
}

// 목적: active draft를 최신 identity 확인 후 한 번만 commit
// 입력: session/base content/latest draft/projection identity
// 출력: committed full recipe snapshot
client::EditorResult EditorOrchestrator::commitLocalMaskEdit(const client::CommitLocalMaskEditCommand& command)
{
    const auto current = editorSnapshot();
    if (!m_localMaskEdit.has_value() || m_localMaskEdit->snapshot.invalidated ||
        command.sessionId != m_localMaskEdit->snapshot.sessionId ||
        command.expectedDraftRevision != m_localMaskEdit->snapshot.draftRevision ||
        command.expectedContentRevision != m_localMaskEdit->snapshot.baseContentRevision ||
        command.expectedContentRevision != current.contentRevision ||
        command.projectionId != m_localMaskEdit->snapshot.projectionId || !m_sourceProcessingAllowed ||
        !m_maskProjection.has_value() || command.projectionId != m_maskProjection->projectionId)
    {
        return maskFailure(client::ClientErrorCode::Conflict, "Local mask commit identity is stale.");
    }
    auto recipe = m_currentRecipe;
    recipe.localMasks = m_localMaskEdit->document;
    m_localMaskEdit.reset();
    return applyRecipeChange(recipe);
}

// 목적: active draft만 취소하고 committed Preview 재요청
// 입력: active session ID
// 출력: history/dirty 불변 snapshot
client::EditorResult EditorOrchestrator::cancelLocalMaskEdit(std::uint64_t sessionId)
{
    if (!m_localMaskEdit.has_value() || sessionId != m_localMaskEdit->snapshot.sessionId)
    {
        return maskFailure(client::ClientErrorCode::Conflict, "Local mask session is not active.");
    }
    m_localMaskEdit.reset();
    scheduleFinalPreview(m_previewTargetSize, PreviewProgression::FinalOnly, PreviewTiming::Debounced);
    scheduleDevelopPersistence();
    publishStateChanged();
    return client::EditorResult::success(editorSnapshot());
}

// 목적: 전체 recipe 변경을 하나의 history authority에 반영
// 입력: validated recipe
// 출력: no-op 또는 갱신된 aggregate snapshot
client::EditorResult EditorOrchestrator::applyRecipeChange(const types::DevelopRecipe& recipe)
{
    if (develop::findLocalMaskDocumentValidationIssue(recipe.localMasks).has_value())
    {
        return maskFailure(client::ClientErrorCode::InvalidArgument, "Invalid local mask document.");
    }
    if (m_developHistory.updateRecipe(currentHistoryKey(), recipe))
    {
        m_currentRecipe = recipe;
    }
    scheduleFinalPreview(m_previewTargetSize, PreviewProgression::FinalOnly, PreviewTiming::Debounced);
    scheduleDevelopPersistence();
    publishStateChanged();
    return client::EditorResult::success(editorSnapshot());
}

// 목적: mask 활성 상태를 한 undo 단위로 변경
// 입력: expected photo/content/mask identity와 enabled
// 출력: aggregate snapshot
client::EditorResult EditorOrchestrator::setLocalMaskEnabled(const client::SetLocalMaskEnabledCommand& command)
{
    if (const auto error = validateRecipeTarget(command.target); error.has_value())
    {
        return client::EditorResult::failure(*error);
    }
    auto recipe = m_currentRecipe;
    const auto index = maskIndex(recipe.localMasks, command.maskId);
    if (index == recipe.localMasks.masks.size())
    {
        return maskFailure(client::ClientErrorCode::NotFound, "Local mask does not exist.");
    }
    recipe.localMasks.masks[index].enabled = command.enabled;
    return applyRecipeChange(recipe);
}

// 목적: mask 삭제와 canonical empty 복원을 한 history 단위로 수행
// 입력: expected photo/content/mask identity
// 출력: aggregate snapshot
client::EditorResult EditorOrchestrator::removeLocalMask(const client::RemoveLocalMaskCommand& command)
{
    if (const auto error = validateRecipeTarget(command.target); error.has_value())
    {
        return client::EditorResult::failure(*error);
    }
    auto recipe = m_currentRecipe;
    const auto index = maskIndex(recipe.localMasks, command.maskId);
    if (index == recipe.localMasks.masks.size())
    {
        return maskFailure(client::ClientErrorCode::NotFound, "Local mask does not exist.");
    }
    recipe.localMasks.masks.erase(recipe.localMasks.masks.begin() + static_cast<std::ptrdiff_t>(index));
    if (recipe.localMasks.masks.empty())
    {
        recipe.localMasks = {};
    }
    return applyRecipeChange(recipe);
}

// 목적: stable mask ID 전체 permutation 검증 후 순서 변경
// 입력: expected identity와 order
// 출력: 한 history 단위 snapshot 또는 invalid permutation 오류
client::EditorResult EditorOrchestrator::reorderLocalMasks(const client::ReorderLocalMasksCommand& command)
{
    if (const auto error = validateRecipeTarget(command.target); error.has_value())
    {
        return client::EditorResult::failure(*error);
    }
    auto recipe = m_currentRecipe;
    if (command.order.size() != recipe.localMasks.masks.size())
    {
        return maskFailure(client::ClientErrorCode::InvalidArgument, "Mask order must contain every ID once.");
    }
    std::set<types::LocalMaskId> seen;
    for (std::size_t index = 0; index < command.order.size(); ++index)
    {
        const auto original = maskIndex(m_currentRecipe.localMasks, command.order[index]);
        if (original == command.order.size() || !seen.insert(command.order[index]).second)
        {
            return maskFailure(client::ClientErrorCode::InvalidArgument, "Mask order is not a unique permutation.");
        }
        recipe.localMasks.masks[index] = m_currentRecipe.localMasks.masks[original];
    }
    return applyRecipeChange(recipe);
}

// 목적: 전체 Editor history의 top을 누락 없이 undo
// 입력: expected photo/content identity
// 출력: global/local을 함께 보여 주는 snapshot
client::EditorResult EditorOrchestrator::undoEditor(const client::EditorRecipeCommandTarget& target)
{
    if (const auto error = validateRecipeTarget(target); error.has_value())
    {
        return client::EditorResult::failure(*error);
    }
    const auto recipe = m_developHistory.undoRecipe(currentHistoryKey());
    if (!recipe.has_value())
    {
        return maskFailure(client::ClientErrorCode::Conflict, "No Editor history can be undone.");
    }
    m_currentRecipe = *recipe;
    resetMaskProjection();
    scheduleDevelopPersistence();
    scheduleFinalPreview(m_previewTargetSize, PreviewProgression::FinalOnly, PreviewTiming::Debounced);
    publishStateChanged();
    return client::EditorResult::success(editorSnapshot());
}

// 목적: 전체 Editor history의 top을 누락 없이 redo
// 입력: expected photo/content identity
// 출력: global/local을 함께 보여 주는 snapshot
client::EditorResult EditorOrchestrator::redoEditor(const client::EditorRecipeCommandTarget& target)
{
    if (const auto error = validateRecipeTarget(target); error.has_value())
    {
        return client::EditorResult::failure(*error);
    }
    const auto recipe = m_developHistory.redoRecipe(currentHistoryKey());
    if (!recipe.has_value())
    {
        return maskFailure(client::ClientErrorCode::Conflict, "No Editor history can be redone.");
    }
    m_currentRecipe = *recipe;
    resetMaskProjection();
    scheduleDevelopPersistence();
    scheduleFinalPreview(m_previewTargetSize, PreviewProgression::FinalOnly, PreviewTiming::Debounced);
    publishStateChanged();
    return client::EditorResult::success(editorSnapshot());
}

// 목적: request가 committed 또는 draft document를 정확히 캡처하게 함
// 입력: 없음
// 출력: session owner가 보유한 source-fixed document
const types::LocalMaskDocument& EditorOrchestrator::previewLocalMasks() const
{
    return m_localMaskEdit.has_value() && !m_localMaskEdit->snapshot.invalidated ? m_localMaskEdit->document
                                                                                 : m_currentRecipe.localMasks;
}

// 목적: 모든 보정 Preview request에 같은 local content identity 캡처
// 입력: request
// 출력: immutable full recipe와 optional draft identity
void EditorOrchestrator::captureMaskPreviewRequest(PreviewRequest& request)
{
    request.sourceReadContext = captureSourceReadContext();
    request.localMasks = previewLocalMasks();
    request.photo.localMaskRevision = m_developHistory.localRevision(currentHistoryKey());
    if (m_localMaskEdit.has_value() && !m_localMaskEdit->snapshot.invalidated)
    {
        request.photo.maskEditSessionId = m_localMaskEdit->snapshot.sessionId;
        request.photo.maskDraftRevision = m_localMaskEdit->snapshot.draftRevision;
    }
}

// 목적: Catalog 검증 baseline과 source/session 변경을 owner-local read token에 반영
// 입력: 현재 Editor source와 Catalog fingerprint
// 출력: 캡처된 context; 기존 metadata/hash baseline만 사용
std::optional<PreviewSourceReadContext> EditorOrchestrator::captureSourceReadContext()
{
    const auto binding = m_currentSourceState == catalog::SourceBindingState::Available
                             ? preview::capturePreviewSourceBinding(m_currentSource.path, m_currentFingerprint)
                             : std::nullopt;
    PreviewSourceReadContext next{0, currentHistoryKey(), m_currentSource.path, binding};
    if (m_sourceReadContext && m_sourceReadContext->sessionKey == next.sessionKey &&
        m_sourceReadContext->sourcePath == next.sourcePath && m_sourceReadContext->binding == next.binding)
    {
        return m_sourceReadContext;
    }
    if (m_nextSourceReadToken == std::numeric_limits<std::uint64_t>::max())
    {
        m_sourceReadContext.reset();
        return std::nullopt;
    }
    next.bindingToken = ++m_nextSourceReadToken;
    m_sourceReadContext = std::move(next);
    return m_sourceReadContext;
}

// 목적: 현재 fingerprint를 과거 결과에 붙이지 않고 captured source context 비교
// 입력: worker result의 실제 request context
// 출력: owner의 최신 source read context와 같으면 true
bool EditorOrchestrator::isCurrentSourceRead(const PreviewResult& result) const
{
    return result.sourceReadContext == m_sourceReadContext;
}

// 목적: 늦은 local commit/draft frame을 구별
// 입력: photo
// 출력: 현재 local revision/session/draft와 일치하면 true
bool EditorOrchestrator::isCurrentMaskContent(const PhotoSnapshot& photo) const
{
    const auto session =
        m_localMaskEdit.has_value() && !m_localMaskEdit->snapshot.invalidated ? m_localMaskEdit->snapshot.sessionId : 0;
    const auto draft = session != 0 ? m_localMaskEdit->snapshot.draftRevision : 0;
    return photo.localMaskRevision == m_developHistory.localRevision(currentHistoryKey()) &&
           photo.maskEditSessionId == session && photo.maskDraftRevision == draft;
}

}  // namespace flexraw::core::orchestration
