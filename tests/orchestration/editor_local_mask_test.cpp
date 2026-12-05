#include <algorithm>
#include <atomic>
#include <functional>
#include <mutex>

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QTemporaryDir>
#include <QThread>

#include <gtest/gtest.h>

#include "catalog_orchestrator.h"
#include "editor_orchestrator.h"
#include "export_pipeline.h"
#include "geometry_processing.h"
#include "preview_orchestrator.h"
#include "preview_pipeline.h"
#include "test_application.h"
#include "test_path_identity_service.h"

namespace flexraw::core::orchestration
{
namespace
{

// 목적: Qt owner event를 처리하며 비동기 contract 상태를 bounded wait
// 입력: predicate와 timeout
// 출력: 제한 시간 내 조건 충족 여부
bool waitForMaskState(const std::function<bool()>& predicate, int timeoutMs = 3000)
{
    QElapsedTimer timer;
    timer.start();
    while (!predicate() && timer.elapsed() < timeoutMs)
    {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        QThread::msleep(1);
    }
    return predicate();
}

class MaskContractPipeline final : public IPreviewPipeline
{
public:
    // 목적: 실제 파일 decode 대신 검증 가능한 source geometry와 request identity 제공
    // 입력: full recipe request와 tier
    // 출력: deterministic frame; 실제 mask 처리 화질 acceptance를 뜻하지 않음
    PreviewPipelineResult render(const PreviewRequest& request, PreviewTier, const types::CancellationToken&) override
    {
        {
            const std::lock_guard lock(m_mutex);
            m_requests.push_back(request);
        }
        const auto size = geometry::resolveRightAngleOutputSize(640, 480, request.params.rightAngleRotation);
        const auto plan =
            geometry::resolveGeometryPlan(size.value().width, size.value().height, request.params.crop, 0);
        const auto detail = request.detailRegion;
        QImage image(detail ? static_cast<int>(detail->width) : 2,
                     detail ? static_cast<int>(detail->height) : 2,
                     QImage::Format_RGBA8888);
        image.fill(Qt::black);
        PreviewPipelineFrame frame;
        frame.image = image;
        frame.sourceSize = QSize{static_cast<int>(plan.value().developRegion.width),
                                 static_cast<int>(plan.value().developRegion.height)};
        frame.editableSourceGeometry = PreviewEditableSourceGeometry{
            {640, 480}, 1, request.params.rightAngleRotation, size.value(), plan.value().developRegion};
        if (detail)
        {
            auto& region = frame.editableSourceGeometry->frameRegion;
            region = {region.x + detail->x, region.y + detail->y, detail->width, detail->height};
        }
        if (malformedGeometry)
        {
            frame.editableSourceGeometry->frameRegion.width++;
        }
        frame.sourceBinding =
            includeSourceBinding && request.sourceReadContext ? request.sourceReadContext->binding : std::nullopt;
        return PreviewPipelineResult::success(std::move(frame));
    }

    // 목적: test가 worker request의 full recipe와 transient identity 확인
    // 입력: 없음
    // 출력: 동기화된 request 목록 사본
    std::vector<PreviewRequest> requests() const
    {
        const std::lock_guard lock(m_mutex);
        return m_requests;
    }

    std::atomic_bool includeSourceBinding{true};
    std::atomic_bool malformedGeometry{false};

private:
    mutable std::mutex m_mutex;
    std::vector<PreviewRequest> m_requests;
};

class MaskReceiptConnection
{
public:
    // 목적: 임시 Catalog에 후속 writer를 재현할 test-only SQL connection 생성
    // 입력: 임시 Catalog 경로
    // 출력: test 수명에 제한된 connection
    explicit MaskReceiptConnection(const QString& path)
        : database(QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), QStringLiteral("mask-receipt-test")))
    {
        database.setDatabaseName(path);
        (void)database.open();
    }

    // 목적: test connection과 파일 handle 정리
    // 입력: 없음
    // 출력: Qt registry에 connection이 남지 않음
    ~MaskReceiptConnection()
    {
        database.close();
        database = {};
        QSqlDatabase::removeDatabase(QStringLiteral("mask-receipt-test"));
    }

    QSqlDatabase database;
};

class LocalMaskEditorTest : public ::testing::Test
{
protected:
    // 목적: 실제 Catalog/source verification과 fake processing consumer 조립
    // 입력: 없음
    // 출력: accepted exact projection을 가진 Editor
    void SetUp() override
    {
        (void)test::application();
        ASSERT_TRUE(directory.isValid());
        sourcePath = QDir(directory.path()).filePath(QStringLiteral("mask.ARW"));
        catalogPath = QDir(directory.path()).filePath(QStringLiteral("library.db"));
        QFile file(sourcePath);
        ASSERT_TRUE(file.open(QIODevice::WriteOnly));
        ASSERT_EQ(file.write("mask-contract-source"), 20);
        file.close();
        ASSERT_TRUE(catalog.openCatalog(catalogPath).hasValue());
        const auto registered = catalog.registerPhoto(
            {{sourcePath, QStringLiteral("arw"), QStringLiteral("mask.ARW"), types::SupportedFileKind::Raw},
             types::FileScanStatus::Ready});
        ASSERT_TRUE(registered.hasValue());
        photoId = registered.value();
        ASSERT_TRUE(waitForMaskState([&] {
            const auto state = catalog.resolvePhoto(photoId);
            return state.hasValue() && types::hasSourceContentHash(state.value().photo.fingerprint);
        }));
        auto ownedPipeline = std::make_unique<MaskContractPipeline>();
        pipeline = ownedPipeline.get();
        preview = std::make_unique<PreviewOrchestrator>(std::move(ownedPipeline));
        editor = std::make_unique<EditorOrchestrator>(
            *preview, catalog, client::EditorPersistenceMode::ExplicitOnly, nullptr, true);
        ASSERT_TRUE(editor->selectCatalogPhoto(photoId, QSize{640, 480}).hasValue());
        ASSERT_TRUE(waitForProjection());
    }

    // 목적: 후속 Final의 accepted projection 대기
    // 입력: 없음
    // 출력: projection이 현재 snapshot에 있으면 true
    bool waitForProjection()
    {
        return waitForMaskState([&] { return editor->editorSnapshot().maskProjection.has_value(); });
    }

    // 목적: 최신 expected photo/content target 생성
    // 입력: 없음
    // 출력: 현재 session의 CAS identity
    client::EditorRecipeCommandTarget target() const
    {
        const auto state = editor->editorSnapshot();
        return {state.photoId, state.contentRevision};
    }

    // 목적: 신규 또는 기존 mask 편집 시작
    // 입력: optional ID와 신규 kind
    // 출력: begin 결과
    client::EditorResult begin(std::optional<types::LocalMaskId> id = std::nullopt,
                               client::NewLocalMaskKind kind = client::NewLocalMaskKind::LinearGradient)
    {
        const auto state = editor->editorSnapshot();
        return editor->beginLocalMaskEdit({target(), state.maskProjection->projectionId, id, kind});
    }

    // 목적: 최신 active draft identity로 commit
    // 입력: 없음
    // 출력: commit 결과
    client::EditorResult commit()
    {
        const auto state = editor->editorSnapshot();
        const auto& draft = *state.localMaskDraft;
        return editor->commitLocalMaskEdit(
            {draft.sessionId, draft.baseContentRevision, draft.draftRevision, draft.projectionId});
    }

    QTemporaryDir directory;
    QString sourcePath;
    QString catalogPath;
    types::PhotoId photoId;
    CatalogOrchestrator catalog;
    MaskContractPipeline* pipeline{nullptr};
    std::unique_ptr<PreviewOrchestrator> preview;
    std::unique_ptr<EditorOrchestrator> editor;
};

TEST_F(LocalMaskEditorTest, ProductionCapabilityStaysDisabledWithoutConsumerOptIn)
{
    editor.reset();
    editor = std::make_unique<EditorOrchestrator>(*preview, catalog);
    ASSERT_TRUE(editor->selectCatalogPhoto(photoId, QSize{640, 480}).hasValue());
    ASSERT_TRUE(waitForProjection());
    EXPECT_FALSE(editor->editorSnapshot().localMaskMutationAvailable);
    const auto result = begin();
    ASSERT_TRUE(result.hasError());
    EXPECT_EQ(result.error().code, client::ClientErrorCode::UnsupportedFormat);
}

TEST_F(LocalMaskEditorTest, DraftStaysTransientAndCommitChangesOnlyLocalRevisionOnce)
{
    const auto initial = editor->editorSnapshot();
    const auto started = begin();
    ASSERT_TRUE(started.hasValue());
    const auto draft = *started.value().localMaskDraft;
    EXPECT_TRUE(started.value().sourceFixedLocalMasks.masks.empty());
    EXPECT_FALSE(started.value().dirty);
    EXPECT_TRUE(started.value().anyEditActive);
    EXPECT_EQ(started.value().contentRevision, initial.contentRevision);
    EXPECT_EQ(started.value().contentRevision.develop, started.value().developRevision);
    const auto changed = editor->updateLocalMaskDraft({draft.sessionId, 0, draft.projectionId, std::nullopt, 0.7F});
    ASSERT_TRUE(changed.hasValue());
    EXPECT_EQ(changed.value().localMaskDraft->draftRevision, 1U);
    EXPECT_FALSE(changed.value().canUndo);
    EXPECT_FALSE(changed.value().dirty);
    const auto stale = editor->updateLocalMaskDraft({draft.sessionId, 0, draft.projectionId, std::nullopt, 1.0F});
    ASSERT_TRUE(stale.hasError());
    EXPECT_EQ(stale.error().code, client::ClientErrorCode::Conflict);
    ASSERT_TRUE(editor->saveDevelopState().hasError());
    EXPECT_EQ(editor->editorSnapshot().persistenceState, client::EditorPersistenceState::Clean);
    EXPECT_TRUE(editor->beginAdjustment().hasError());
    EXPECT_TRUE(editor->setPreviewCropEditing({true}).hasError());
    EXPECT_TRUE(editor->setPreviewComparison({true}).hasError());
    EXPECT_TRUE(editor->selectCatalogPhoto(photoId, QSize{640, 480}).hasError());
    EXPECT_TRUE(editor->clearEditorSelection().hasError());
    const auto saved = commit();
    ASSERT_TRUE(saved.hasValue());
    EXPECT_FALSE(saved.value().localMaskDraft.has_value());
    EXPECT_EQ(saved.value().contentRevision.develop, initial.contentRevision.develop);
    EXPECT_EQ(saved.value().contentRevision.localMasks.value, initial.contentRevision.localMasks.value + 1);
    ASSERT_EQ(saved.value().sourceFixedLocalMasks.masks.size(), 1U);
    EXPECT_EQ(saved.value().sourceFixedLocalMasks.masks.front().id, draft.projectedMask.id);
    EXPECT_FLOAT_EQ(saved.value().sourceFixedLocalMasks.masks.front().exposureEv, 0.7F);
    EXPECT_TRUE(saved.value().dirty);
    EXPECT_TRUE(saved.value().canUndo);
    EXPECT_FALSE(saved.value().legacyUndoSupported);
    EXPECT_EQ(editor->undoDevelop().error().code, client::ClientErrorCode::UnsupportedFormat);
    EXPECT_TRUE(editor->cancelLocalMaskEdit(draft.sessionId).hasError());
}

TEST_F(LocalMaskEditorTest, CancelDoesNotReuseIdsAndNoOpExistingCommitAddsNoHistory)
{
    const auto first = begin();
    ASSERT_TRUE(first.hasValue());
    const auto cancelled = *first.value().localMaskDraft;
    ASSERT_TRUE(editor->cancelLocalMaskEdit(cancelled.sessionId).hasValue());
    EXPECT_FALSE(editor->editorSnapshot().dirty);
    EXPECT_FALSE(editor->editorSnapshot().canUndo);
    const auto second = begin();
    ASSERT_TRUE(second.hasValue());
    EXPECT_NE(second.value().localMaskDraft->projectedMask.id, cancelled.projectedMask.id);
    const auto created = commit();
    ASSERT_TRUE(created.hasValue());
    const auto revision = created.value().contentRevision;
    const auto document = created.value().sourceFixedLocalMasks;
    const auto edit = begin(document.masks.front().id);
    ASSERT_TRUE(edit.hasValue());
    const auto& draft = *edit.value().localMaskDraft;
    ASSERT_TRUE(
        editor
            ->updateLocalMaskDraft({draft.sessionId, 0, draft.projectionId, draft.projectedMask.geometry, std::nullopt})
            .hasValue());
    const auto noOp = commit();
    ASSERT_TRUE(noOp.hasValue());
    EXPECT_EQ(noOp.value().contentRevision, revision);
    EXPECT_EQ(noOp.value().sourceFixedLocalMasks, document);
    const auto undone = editor->undoEditor(target());
    ASSERT_TRUE(undone.hasValue());
    EXPECT_TRUE(undone.value().sourceFixedLocalMasks.masks.empty());
    EXPECT_FALSE(undone.value().canUndo);
    EXPECT_FALSE(undone.value().dirty);
}

TEST_F(LocalMaskEditorTest, DiscreteCommandsValidatePermutationAndShareGlobalHistory)
{
    ASSERT_TRUE(begin().hasValue());
    ASSERT_TRUE(commit().hasValue());
    ASSERT_TRUE(begin(std::nullopt, client::NewLocalMaskKind::RadialGradient).hasValue());
    ASSERT_TRUE(commit().hasValue());
    auto state = editor->editorSnapshot();
    const auto first = state.sourceFixedLocalMasks.masks[0].id;
    const auto second = state.sourceFixedLocalMasks.masks[1].id;
    EXPECT_TRUE(editor->reorderLocalMasks({target(), {first, first}}).hasError());
    const auto reordered = editor->reorderLocalMasks({target(), {second, first}});
    ASSERT_TRUE(reordered.hasValue());
    EXPECT_EQ(reordered.value().sourceFixedLocalMasks.masks[0].id, second);
    const auto toggled = editor->setLocalMaskEnabled({target(), first, false});
    ASSERT_TRUE(toggled.hasValue());
    EXPECT_FALSE(toggled.value().sourceFixedLocalMasks.masks[1].enabled);
    const auto revision = toggled.value().contentRevision;
    ASSERT_TRUE(editor->setLocalMaskEnabled({target(), first, false}).hasValue());
    EXPECT_EQ(editor->editorSnapshot().contentRevision, revision);
    auto params = editor->editorSnapshot().params;
    params.exposureEv = 0.4F;
    ASSERT_TRUE(editor->updateDevelopParams({params}).hasValue());
    ASSERT_TRUE(editor->undoDevelop().hasValue());
    EXPECT_EQ(editor->editorSnapshot().sourceFixedLocalMasks, toggled.value().sourceFixedLocalMasks);
    ASSERT_TRUE(editor->undoEditor(target()).hasValue());
    EXPECT_TRUE(editor->editorSnapshot().sourceFixedLocalMasks.masks[1].enabled);
    ASSERT_TRUE(editor->removeLocalMask({target(), first}).hasValue());
    ASSERT_TRUE(editor->removeLocalMask({target(), second}).hasValue());
    EXPECT_FALSE(editor->editorSnapshot().sourceFixedLocalMasks.sourceBasis.has_value());
    ASSERT_TRUE(editor->undoEditor(target()).hasValue());
    EXPECT_EQ(editor->editorSnapshot().sourceFixedLocalMasks.masks.front().id, second);
}

TEST_F(LocalMaskEditorTest, OwnFinalAndViewportReplacementKeepDraftIdentity)
{
    const auto started = begin();
    ASSERT_TRUE(started.hasValue());
    const auto draft = *started.value().localMaskDraft;
    ASSERT_TRUE(editor->updateLocalMaskDraft({draft.sessionId, 0, draft.projectionId, std::nullopt, 0.5F}).hasValue());
    ASSERT_TRUE(editor->setPreviewViewport({{500, 350}}).hasValue());
    ASSERT_TRUE(waitForMaskState([&] {
        const auto requests = pipeline->requests();
        return std::any_of(requests.begin(),
                           requests.end(),
                           [&](const auto& request) {
                               return request.photo.maskEditSessionId == draft.sessionId &&
                                      request.photo.maskDraftRevision == 1 &&
                                      request.renderMode == PreviewRenderMode::Final;
                           }) &&
               editor->activePreviewRequestId() == 0;
    }));
    const auto state = editor->editorSnapshot();
    ASSERT_TRUE(state.localMaskDraft.has_value());
    EXPECT_FALSE(state.localMaskDraft->invalidated);
    EXPECT_EQ(state.localMaskDraft->sessionId, draft.sessionId);
    EXPECT_EQ(state.maskProjection->projectionId, draft.projectionId);
    ASSERT_TRUE(commit().hasValue());
}

TEST_F(LocalMaskEditorTest, RotationAndCropKeepStoredMaskSourceFixed)
{
    ASSERT_TRUE(begin(std::nullopt, client::NewLocalMaskKind::RadialGradient).hasValue());
    const auto created = commit();
    ASSERT_TRUE(created.hasValue());
    const auto stored = created.value().sourceFixedLocalMasks;
    auto params = created.value().params;
    params.rightAngleRotation = types::RightAngleRotation::Clockwise90;
    params.crop = {0.1, 0.2, 0.8, 0.9};
    ASSERT_TRUE(editor->updateDevelopParams({params}).hasValue());
    ASSERT_TRUE(waitForProjection());
    const auto state = editor->editorSnapshot();
    EXPECT_EQ(state.sourceFixedLocalMasks, stored);
    EXPECT_EQ(state.contentRevision.localMasks, created.value().contentRevision.localMasks);
    EXPECT_EQ(state.maskProjection->canonicalFullGeometry, (types::PixelSize{480, 640}));
    const auto plan = geometry::resolveGeometryPlan(480, 640, params.crop, 0);
    EXPECT_EQ(state.maskProjection->committedCropRegion, plan.value().developRegion);
    const auto edit = begin(stored.masks.front().id);
    ASSERT_TRUE(edit.hasValue());
    ASSERT_TRUE(commit().hasValue());
    EXPECT_EQ(editor->editorSnapshot().sourceFixedLocalMasks, stored);
}

TEST_F(LocalMaskEditorTest, FullRecipeSaveAndConflictPreserveAggregateDirtyState)
{
    ASSERT_TRUE(begin().hasValue());
    ASSERT_TRUE(commit().hasValue());
    const auto saved = editor->saveDevelopState();
    ASSERT_TRUE(saved.hasValue());
    EXPECT_FALSE(saved.value().dirty);
    const auto resolved = catalog.resolvePhoto(photoId);
    ASSERT_TRUE(resolved.hasValue());
    EXPECT_EQ(resolved.value().localMasks, saved.value().sourceFixedLocalMasks);
    ASSERT_TRUE(editor->setLocalMaskEnabled({target(), saved.value().sourceFixedLocalMasks.masks.front().id, false})
                    .hasValue());
    auto external = types::DevelopRecipe{resolved.value().developParams, resolved.value().localMasks};
    external.params.exposureEv = 1.0F;
    ASSERT_TRUE(catalog.saveDevelopRecipe(photoId, external, resolved.value().persistedRevision).hasValue());
    const auto beforeFailure = editor->editorSnapshot();
    const auto failed = editor->saveDevelopState();
    ASSERT_TRUE(failed.hasError());
    EXPECT_EQ(failed.error().code, client::ClientErrorCode::Conflict);
    const auto afterFailure = editor->editorSnapshot();
    EXPECT_EQ(afterFailure.sourceFixedLocalMasks, beforeFailure.sourceFixedLocalMasks);
    EXPECT_EQ(afterFailure.contentRevision, beforeFailure.contentRevision);
    EXPECT_EQ(afterFailure.persistedRevision, beforeFailure.persistedRevision);
    EXPECT_TRUE(afterFailure.dirty);
    EXPECT_EQ(afterFailure.persistenceState, client::EditorPersistenceState::Failed);
    EXPECT_EQ(catalog.resolvePhoto(photoId).value().localMasks, external.localMasks);
}

TEST_F(LocalMaskEditorTest, UnsupportedRecipeIsVisibleButCannotRenderOrEnableLegacyEditing)
{
    ASSERT_TRUE(begin().hasValue());
    const auto committed = commit();
    ASSERT_TRUE(committed.hasValue());
    ASSERT_TRUE(editor->saveDevelopState().hasValue());
    const auto document = committed.value().sourceFixedLocalMasks;
    editor.reset();
    editor = std::make_unique<EditorOrchestrator>(*preview, catalog);
    int published = 0;
    QObject::connect(editor.get(), &EditorOrchestrator::previewUpdated, [&](const auto&) { ++published; });
    ASSERT_TRUE(editor->selectCatalogPhoto(photoId, QSize{640, 480}).hasValue());
    const auto state = editor->editorSnapshot();
    EXPECT_EQ(state.sourceFixedLocalMasks, document);
    EXPECT_FALSE(state.sourceProcessingAllowed);
    EXPECT_FALSE(state.localMaskMutationAvailable);
    ASSERT_TRUE(state.recipeProcessingError.has_value());
    EXPECT_EQ(state.recipeProcessingError->code, client::ClientErrorCode::UnsupportedFormat);
    EXPECT_TRUE(editor->updateDevelopParams({state.params}).hasError());
    EXPECT_TRUE(editor->setPreviewComparison({true}).hasError());
    EXPECT_TRUE(editor->setPreviewCropEditing({true}).hasError());
    QElapsedTimer timer;
    timer.start();
    ASSERT_TRUE(waitForMaskState([&] { return timer.elapsed() >= 300; }));
    EXPECT_EQ(published, 0);
    EXPECT_EQ(editor->editorSnapshot().sourceFixedLocalMasks, document);
}

TEST_F(LocalMaskEditorTest, AutosaveDefersDuringDraftAndResumesAfterCancel)
{
    editor.reset();
    editor =
        std::make_unique<EditorOrchestrator>(*preview, catalog, client::EditorPersistenceMode::AutoSave, nullptr, true);
    ASSERT_TRUE(editor->selectCatalogPhoto(photoId, QSize{640, 480}).hasValue());
    ASSERT_TRUE(waitForProjection());
    auto params = editor->editorSnapshot().params;
    params.exposureEv = 0.3F;
    ASSERT_TRUE(editor->updateDevelopParams({params}).hasValue());
    const auto draft = begin();
    ASSERT_TRUE(draft.hasValue());
    QElapsedTimer timer;
    timer.start();
    ASSERT_TRUE(waitForMaskState([&] { return timer.elapsed() >= 700; }));
    const auto stored = catalog.resolvePhoto(photoId);
    ASSERT_TRUE(stored.hasValue());
    EXPECT_EQ(stored.value().persistedRevision, 0U);
    EXPECT_TRUE(stored.value().localMasks.masks.empty());
    EXPECT_EQ(editor->editorSnapshot().persistenceState, client::EditorPersistenceState::Pending);
    ASSERT_TRUE(editor->cancelLocalMaskEdit(draft.value().localMaskDraft->sessionId).hasValue());
    ASSERT_TRUE(waitForMaskState([&] { return !editor->editorSnapshot().dirty; }));
    EXPECT_FLOAT_EQ(catalog.resolvePhoto(photoId).value().developParams.exposureEv, 0.3F);
    EXPECT_TRUE(catalog.resolvePhoto(photoId).value().localMasks.masks.empty());
}

TEST_F(LocalMaskEditorTest, ChangedSourceInvalidatesDraftAndCannotRebindStoredMasks)
{
    ASSERT_TRUE(begin().hasValue());
    const auto committed = commit();
    ASSERT_TRUE(committed.hasValue());
    ASSERT_TRUE(editor->saveDevelopState().hasValue());
    ASSERT_TRUE(begin(committed.value().sourceFixedLocalMasks.masks.front().id).hasValue());
    QFile file(sourcePath);
    ASSERT_TRUE(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
    ASSERT_GT(file.write("different source bytes and size"), 0);
    file.close();
    ASSERT_TRUE(catalog.resolvePhoto(photoId).hasValue());
    ASSERT_TRUE(waitForMaskState([&] {
        const auto state = editor->editorSnapshot();
        return state.localMaskDraft.has_value() && state.localMaskDraft->invalidated &&
               state.sourceState == client::CatalogSourceState::ReplacementDetected;
    }));
    EXPECT_EQ(commit().error().code, client::ClientErrorCode::Conflict);
    const auto draft = *editor->editorSnapshot().localMaskDraft;
    ASSERT_TRUE(editor->cancelLocalMaskEdit(draft.sessionId).hasValue());
    bool failed = false;
    QObject::connect(&catalog, &CatalogOrchestrator::sourceBindingFailed, [&](const CatalogIssue& issue) {
        failed = issue.error.code == types::ErrorCode::Conflict;
    });
    ASSERT_TRUE(catalog.acceptReplacement(client::AcceptReplacementCommand{{photoId.value}}).hasValue());
    ASSERT_TRUE(waitForMaskState([&] { return failed; }));
    const auto preserved = catalog.resolvePhoto(photoId);
    ASSERT_TRUE(preserved.hasValue());
    EXPECT_EQ(preserved.value().localMasks, committed.value().sourceFixedLocalMasks);
    EXPECT_EQ(preserved.value().photo.sourceState, catalog::SourceBindingState::ReplacementDetected);
}

TEST_F(LocalMaskEditorTest, CannotBindGeometryToCurrentFingerprintWithoutPixelReadEvidence)
{
    pipeline->includeSourceBinding = false;
    int delivered = 0;
    PreviewResult result;
    QObject::connect(editor.get(), &EditorOrchestrator::previewUpdated, [&](const PreviewResult& frame) {
        ++delivered;
        result = frame;
    });
    ASSERT_TRUE(editor->selectCatalogPhoto(photoId, QSize{640, 480}).hasValue());
    ASSERT_TRUE(waitForMaskState([&] { return delivered > 0; }));
    ASSERT_TRUE(result.sourceReadContext);
    EXPECT_TRUE(result.sourceReadContext->binding);
    EXPECT_TRUE(result.editableSourceGeometry);
    EXPECT_FALSE(result.sourceBinding);
    EXPECT_FALSE(editor->editorSnapshot().maskProjection);
}

TEST_F(LocalMaskEditorTest, VerificationCompletionRequestsNewBoundFinalInsteadOfRelabelingPendingFrame)
{
    const auto resolved = catalog.resolvePhoto(photoId);
    ASSERT_TRUE(resolved.hasValue());
    auto pending = resolved.value().photo;
    pending.sourceState = catalog::SourceBindingState::FingerprintPending;
    pending.fingerprint.sha256.clear();
    emit catalog.sourceBindingUpdated({0, photoId, pending, {}});
    ASSERT_TRUE(waitForMaskState([&] {
        const auto requests = pipeline->requests();
        return !requests.empty() && requests.back().sourceReadContext && !requests.back().sourceReadContext->binding &&
               !editor->editorSnapshot().maskProjection;
    }));
    const auto unbound = pipeline->requests().back();
    emit catalog.sourceBindingUpdated({0, photoId, resolved.value().photo, {}});
    ASSERT_TRUE(waitForProjection());
    const auto bound = pipeline->requests().back();
    ASSERT_TRUE(bound.sourceReadContext);
    ASSERT_TRUE(bound.sourceReadContext->binding);
    EXPECT_NE(bound.sourceReadContext->bindingToken, unbound.sourceReadContext->bindingToken);
    EXPECT_FALSE(unbound.sourceReadContext->binding);
    EXPECT_EQ(bound.sourceReadContext->binding->fingerprint.sha256, resolved.value().photo.fingerprint.sha256);
    EXPECT_NE(bound.previewSequence, unbound.previewSequence);
}

TEST_F(LocalMaskEditorTest, VerificationDuringGesturePreservesInteractiveThrottleAndFinalOnEnd)
{
    const auto resolved = catalog.resolvePhoto(photoId);
    ASSERT_TRUE(resolved.hasValue());
    auto pending = resolved.value().photo;
    pending.sourceState = catalog::SourceBindingState::FingerprintPending;
    pending.fingerprint.sha256.clear();
    emit catalog.sourceBindingUpdated({0, photoId, pending, {}});
    ASSERT_TRUE(waitForMaskState([&] { return !editor->editorSnapshot().maskProjection; }));
    editor->beginEdit();
    auto params = editor->state().params;
    params.exposureEv = 0.5F;
    ASSERT_TRUE(editor->updateDevelopParams(params, QSize{640, 480}));
    ASSERT_TRUE(waitForMaskState([&] {
        const auto requests = pipeline->requests();
        return !requests.empty() && requests.back().renderMode == PreviewRenderMode::Interactive;
    }));
    const auto count = pipeline->requests().size();
    emit catalog.sourceBindingUpdated({0, photoId, resolved.value().photo, {}});
    EXPECT_EQ(pipeline->requests().size(), count);
    editor->endEdit();
    ASSERT_TRUE(waitForProjection());
    const auto final = pipeline->requests().back();
    EXPECT_EQ(final.renderMode, PreviewRenderMode::Final);
    ASSERT_TRUE(final.sourceReadContext);
    EXPECT_TRUE(final.sourceReadContext->binding);
}

TEST_F(LocalMaskEditorTest, ReselectionAfterClearUsesNewSourceReadToken)
{
    const auto original = pipeline->requests().back();
    ASSERT_TRUE(original.sourceReadContext);
    editor->clearSelection();
    ASSERT_TRUE(editor->selectCatalogPhoto(photoId, QSize{640, 480}).hasValue());
    ASSERT_TRUE(waitForProjection());
    const auto current = pipeline->requests().back();
    ASSERT_TRUE(current.sourceReadContext);
    EXPECT_NE(current.sourceReadContext->bindingToken, original.sourceReadContext->bindingToken);
    EXPECT_EQ(current.sourceReadContext->binding, original.sourceReadContext->binding);
}

TEST_F(LocalMaskEditorTest, ExportPreparationCannotHideStoredMasksWithGlobalOverrideOrBatch)
{
    ASSERT_TRUE(begin().hasValue());
    ASSERT_TRUE(commit().hasValue());
    ASSERT_TRUE(editor->saveDevelopState().hasValue());
    FileExportPipeline output(::flexraw::test::testPathIdentityService());
    types::CancellationSource cancellation;
    const auto destination = QDir(directory.path()).filePath(QStringLiteral("export.jpg"));
    ExportFileRequest file{
        {sourcePath, QStringLiteral("arw"), QStringLiteral("mask.ARW"), types::SupportedFileKind::Raw},
        destination,
        catalogPath,
        {},
        {}};
    for (const bool overrideGlobal : {false, true})
    {
        file.developParams = overrideGlobal ? std::optional{types::DevelopParams{}} : std::nullopt;
        const auto prepared = output.prepare(ExportItemListRequest{{file}}, cancellation.token());
        ASSERT_TRUE(prepared.hasValue());
        ASSERT_EQ(prepared.value().items.size(), 1);
        const auto& item = prepared.value().items.front();
        ASSERT_FALSE(item.preparationError);
        ASSERT_TRUE(item.request.recipeOverride);
        EXPECT_EQ(item.request.recipeOverride->localMasks, editor->editorSnapshot().sourceFixedLocalMasks);
        EXPECT_FALSE(output.executeItem(item, cancellation.token()).succeeded);
    }
    const auto batch = output.prepare(
        ExportBatchRequest{directory.path(), directory.path(), catalogPath, types::DevelopParams{}, 1, {}},
        cancellation.token());
    ASSERT_TRUE(batch.hasValue());
    ASSERT_EQ(batch.value().items.size(), 1);
    ASSERT_FALSE(batch.value().items.front().preparationError);
    ASSERT_TRUE(batch.value().items.front().request.recipeOverride);
    EXPECT_EQ(batch.value().items.front().request.recipeOverride->localMasks,
              editor->editorSnapshot().sourceFixedLocalMasks);
    EXPECT_FALSE(QFile::exists(destination));
}

TEST_F(LocalMaskEditorTest, SaveKeepsOwnCasReceiptInsteadOfAdoptingLaterWriterRevision)
{
    ASSERT_TRUE(begin().hasValue());
    ASSERT_TRUE(commit().hasValue());
    MaskReceiptConnection connection(catalogPath);
    ASSERT_TRUE(connection.database.isOpen());
    QSqlQuery trigger(connection.database);
    ASSERT_TRUE(trigger.exec(
        QStringLiteral("CREATE TRIGGER simulate_later_writer AFTER INSERT ON develop_params BEGIN "
                       "UPDATE develop_params SET revision = revision + 1 WHERE photo_id = NEW.photo_id; END")));
    trigger.finish();
    const auto saved = editor->saveDevelopState();
    ASSERT_TRUE(saved.hasValue());
    EXPECT_EQ(saved.value().persistedRevision.value, 1U);
    const auto stored = catalog.resolvePhoto(photoId);
    ASSERT_TRUE(stored.hasValue());
    EXPECT_EQ(stored.value().persistedRevision, 2U);
    const auto again = editor->saveDevelopState();
    ASSERT_TRUE(again.hasError());
    EXPECT_EQ(again.error().code, client::ClientErrorCode::Conflict);
    EXPECT_EQ(editor->editorSnapshot().persistedRevision.value, 1U);
}

TEST_F(LocalMaskEditorTest, CapturedStartAndTerminalKeepRequestIdentityAndRetainFinalParent)
{
    std::vector<client::PreviewCapturedContext> started;
    std::vector<client::PreviewTerminal> terminals;
    QObject observer;
    QObject::connect(editor.get(), &EditorOrchestrator::previewCapturedStarted, &observer, [&](const auto& context) {
        started.push_back(context);
    });
    QObject::connect(editor.get(), &EditorOrchestrator::previewCapturedTerminal, &observer, [&](const auto& terminal) {
        terminals.push_back(terminal);
    });
    ASSERT_TRUE(editor->setPreviewViewport({{510, 370}}).hasValue());
    ASSERT_TRUE(waitForMaskState([&] { return !terminals.empty(); }));
    ASSERT_EQ(started.size(), 1U);
    ASSERT_EQ(terminals.size(), 1U);
    EXPECT_EQ(terminals[0].capturedContext, started[0]);
    EXPECT_EQ(terminals[0].state, client::PreviewTerminalState::Completed);
    EXPECT_FALSE(editor->activePreviewContext(client::PreviewFrameRole::Normal));
    const auto parent = editor->previewExactDetailParent(client::PreviewFrameRole::Normal);
    ASSERT_TRUE(parent);
    EXPECT_EQ(parent->context, started[0]);
    EXPECT_EQ(parent->projection.canonicalRegion, (types::PixelRect{0, 0, 640, 480}));
    emit preview->previewCompleted(started[0].requestId.value);
    emit preview->previewCancelled(started[0].requestId.value);
    EXPECT_EQ(terminals.size(), 1U);
    EXPECT_EQ(editor->previewExactDetailParent(client::PreviewFrameRole::Normal), parent);
}

TEST_F(LocalMaskEditorTest, CommonEditableSourceExposesPendingContextWithoutEnablingCrop)
{
    const auto before = pipeline->requests().size();
    const auto enabled = editor->setPreviewEditableSource({true});
    ASSERT_TRUE(enabled.hasValue());
    ASSERT_TRUE(enabled.value().activeCapturedContext);
    const auto captured = *enabled.value().activeCapturedContext;
    EXPECT_EQ(captured.role, client::PreviewFrameRole::EditableTool);
    EXPECT_EQ(enabled.value().activeRequestId, captured.requestId);
    EXPECT_EQ(captured.contentRevision, editor->editorSnapshot().contentRevision);
    EXPECT_EQ(captured.sourceBindingToken, editor->previewSourceBindingToken());
    EXPECT_FALSE(editor->previewCropEditingState().enabled);
    ASSERT_TRUE(waitForMaskState([&] {
        return editor->previewExactDetailParent(client::PreviewFrameRole::EditableTool).has_value() &&
               !editor->previewEditableSourceState().activeRequestId;
    }));
    const auto parent = editor->previewExactDetailParent(client::PreviewFrameRole::EditableTool);
    ASSERT_TRUE(parent);
    EXPECT_EQ(parent->context, captured);
    ASSERT_TRUE(editor->setPreviewCropEditing({true}).hasValue());
    EXPECT_TRUE(editor->previewCropEditingState().enabled);
    EXPECT_EQ(pipeline->requests().size(), before + 1);
    ASSERT_TRUE(editor->setPreviewCropEditing({false}).hasValue());
    EXPECT_TRUE(editor->previewEditableSourceState().enabled);
    EXPECT_EQ(editor->previewExactDetailParent(client::PreviewFrameRole::EditableTool), parent);
    ASSERT_TRUE(editor->setPreviewEditableSource({false}).hasValue());
    EXPECT_FALSE(editor->previewExactDetailParent(client::PreviewFrameRole::EditableTool));
}

TEST_F(LocalMaskEditorTest, ExactToolDetailUsesFullFrameOutsideCommittedCropAndEchoesBothIdentities)
{
    auto params = editor->editorSnapshot().params;
    params.crop = {0.25, 0.25, 0.75, 0.75};
    ASSERT_TRUE(editor->updateDevelopParams({params}).hasValue());
    ASSERT_TRUE(waitForProjection());
    const auto recipe = editor->editorSnapshot();
    ASSERT_TRUE(editor->setPreviewEditableSource({true}).hasValue());
    ASSERT_TRUE(waitForMaskState(
        [&] { return editor->previewExactDetailParent(client::PreviewFrameRole::EditableTool).has_value(); }));
    const auto parent = *editor->previewExactDetailParent(client::PreviewFrameRole::EditableTool);
    std::optional<PreviewResult> frame;
    QObject observer;
    QObject::connect(editor.get(), &EditorOrchestrator::previewDetailUpdated, &observer, [&](const auto& result) {
        frame = result;
    });
    const client::PreviewSourceRegion region{630, 470, 10, 10};
    const auto submitted = editor->setPreviewDetail({true, {}, region, parent});
    ASSERT_TRUE(submitted.hasValue());
    ASSERT_TRUE(submitted.value().activeCapturedContext);
    EXPECT_EQ(submitted.value().activeCapturedContext->role, client::PreviewFrameRole::Detail);
    EXPECT_NE(submitted.value().activeCapturedContext->requestId, parent.context.requestId);
    ASSERT_TRUE(waitForMaskState([&] { return frame.has_value(); }));
    ASSERT_TRUE(frame->frameProjection);
    EXPECT_EQ(frame->frameProjection->projectionId, parent.projection.projectionId);
    EXPECT_EQ(frame->frameProjection->canonicalRegion, (types::PixelRect{630, 470, 10, 10}));
    EXPECT_EQ(frame->exactParent, parent);
    EXPECT_EQ(frame->capturedContext, submitted.value().activeCapturedContext);
    const auto requests = pipeline->requests();
    ASSERT_TRUE(requests.back().detailRegion);
    EXPECT_EQ(requests.back().params.crop, types::NormalizedCrop{});
    EXPECT_EQ(editor->editorSnapshot().params.crop, recipe.params.crop);
    EXPECT_EQ(editor->editorSnapshot().contentRevision, recipe.contentRevision);
}

TEST_F(LocalMaskEditorTest, ExactNormalDetailAddsCropOriginOnceAndRejectsConflictingOrStaleParent)
{
    auto params = editor->editorSnapshot().params;
    params.crop = {0.25, 0.25, 0.75, 0.75};
    ASSERT_TRUE(editor->updateDevelopParams({params}).hasValue());
    ASSERT_TRUE(waitForProjection());
    const auto parent = editor->previewExactDetailParent(client::PreviewFrameRole::Normal);
    ASSERT_TRUE(parent);
    const client::PreviewSourceRegion region{5, 7, 10, 11};
    auto invalid = editor->setPreviewDetail({true, {parent->context.requestId.value + 1}, region, parent});
    ASSERT_TRUE(invalid.hasError());
    EXPECT_EQ(invalid.error().code, client::ClientErrorCode::InvalidArgument);
    std::optional<PreviewResult> frame;
    QObject observer;
    QObject::connect(editor.get(), &EditorOrchestrator::previewDetailUpdated, &observer, [&](const auto& result) {
        frame = result;
    });
    ASSERT_TRUE(editor->setPreviewDetail({true, {}, region, parent}).hasValue());
    ASSERT_TRUE(waitForMaskState([&] { return frame.has_value(); }));
    ASSERT_TRUE(frame->frameProjection);
    EXPECT_EQ(frame->frameProjection->canonicalRegion, (types::PixelRect{165, 127, 10, 11}));
    auto stale = *parent;
    stale.context.contentRevision.localMasks.value++;
    invalid = editor->setPreviewDetail({true, {}, region, stale});
    ASSERT_TRUE(invalid.hasError());
    EXPECT_EQ(invalid.error().code, client::ClientErrorCode::Conflict);
}

TEST_F(LocalMaskEditorTest, BeforeCapturesCurrentLocalRevisionWhileRenderingDefaultEmptyRecipe)
{
    ASSERT_TRUE(begin().hasValue());
    ASSERT_TRUE(commit().hasValue());
    ASSERT_TRUE(waitForMaskState(
        [&] { return editor->previewExactDetailParent(client::PreviewFrameRole::Normal).has_value(); }));
    const auto after = editor->previewExactDetailParent(client::PreviewFrameRole::Normal);
    ASSERT_TRUE(after);
    std::optional<PreviewResult> before;
    QObject observer;
    QObject::connect(editor.get(), &EditorOrchestrator::previewComparisonUpdated, &observer, [&](const auto& result) {
        before = result;
    });
    const auto submitted = editor->setPreviewComparison({true});
    ASSERT_TRUE(submitted.hasValue());
    ASSERT_TRUE(submitted.value().activeCapturedContext);
    EXPECT_EQ(submitted.value().activeCapturedContext->contentRevision, editor->editorSnapshot().contentRevision);
    ASSERT_TRUE(waitForMaskState([&] { return before.has_value(); }));
    ASSERT_TRUE(before->frameProjection);
    EXPECT_NE(before->frameProjection->projectionId, after->projection.projectionId);
    EXPECT_EQ(before->capturedContext, submitted.value().activeCapturedContext);
    const auto requests = pipeline->requests();
    EXPECT_EQ(requests.back().params, types::DevelopParams{});
    EXPECT_TRUE(requests.back().localMasks.masks.empty());
}

TEST_F(LocalMaskEditorTest, InvalidPresentGeometryFailsClosedInsteadOfPublishingLegacyFrame)
{
    pipeline->malformedGeometry = true;
    int published = 0;
    std::vector<client::PreviewTerminal> terminals;
    QObject observer;
    QObject::connect(editor.get(), &EditorOrchestrator::previewUpdated, &observer, [&](const auto&) { ++published; });
    QObject::connect(editor.get(), &EditorOrchestrator::previewCapturedTerminal, &observer, [&](const auto& terminal) {
        terminals.push_back(terminal);
    });
    ASSERT_TRUE(editor->setPreviewViewport({{450, 330}}).hasValue());
    ASSERT_TRUE(waitForMaskState([&] { return !terminals.empty(); }));
    ASSERT_EQ(terminals.size(), 1U);
    EXPECT_EQ(terminals[0].state, client::PreviewTerminalState::Failed);
    ASSERT_TRUE(terminals[0].error);
    EXPECT_EQ(terminals[0].error->code, client::ClientErrorCode::InvalidArgument);
    EXPECT_EQ(published, 0);
    EXPECT_FALSE(editor->activePreviewContext(client::PreviewFrameRole::Normal));
}

TEST_F(LocalMaskEditorTest, ExactDetailRejectsMissingReadEvidenceAndDoesNotReplaceParent)
{
    const auto parent = editor->previewExactDetailParent(client::PreviewFrameRole::Normal);
    ASSERT_TRUE(parent);
    pipeline->includeSourceBinding = false;
    int published = 0;
    std::optional<client::PreviewTerminal> failed;
    QObject observer;
    QObject::connect(
        editor.get(), &EditorOrchestrator::previewDetailUpdated, &observer, [&](const auto&) { ++published; });
    QObject::connect(editor.get(), &EditorOrchestrator::previewCapturedTerminal, &observer, [&](const auto& terminal) {
        if (terminal.capturedContext && terminal.capturedContext->role == client::PreviewFrameRole::Detail)
        {
            failed = terminal;
        }
    });
    ASSERT_TRUE(editor->setPreviewDetail({true, {}, {1, 2, 3, 4}, parent}).hasValue());
    ASSERT_TRUE(waitForMaskState([&] { return failed.has_value(); }));
    EXPECT_EQ(failed->state, client::PreviewTerminalState::Failed);
    ASSERT_TRUE(failed->error);
    EXPECT_EQ(failed->error->code, client::ClientErrorCode::Conflict);
    EXPECT_EQ(published, 0);
    EXPECT_EQ(editor->previewExactDetailParent(client::PreviewFrameRole::Normal), parent);
}

TEST_F(LocalMaskEditorTest, CropOnlyRefreshesViewportWithStableProjectionAndRejectsOldParent)
{
    ASSERT_TRUE(editor->setPreviewCropEditing({true}).hasValue());
    ASSERT_TRUE(waitForMaskState(
        [&] { return editor->previewExactDetailParent(client::PreviewFrameRole::EditableTool).has_value(); }));
    const auto original = *editor->previewExactDetailParent(client::PreviewFrameRole::EditableTool);
    const auto recipe = editor->editorSnapshot();
    ASSERT_TRUE(editor->setPreviewViewport({{470, 350}}).hasValue());
    EXPECT_TRUE(editor->previewCropEditingState().enabled);
    EXPECT_FALSE(editor->previewEditableSourceState().enabled);
    EXPECT_FALSE(editor->previewExactDetailParent(client::PreviewFrameRole::EditableTool));
    const auto stale = editor->setPreviewDetail({true, {}, {1, 2, 3, 4}, original});
    ASSERT_TRUE(stale.hasError());
    EXPECT_EQ(stale.error().code, client::ClientErrorCode::Conflict);
    ASSERT_TRUE(waitForMaskState([&] {
        const auto parent = editor->previewExactDetailParent(client::PreviewFrameRole::EditableTool);
        return parent && parent->context.requestId != original.context.requestId;
    }));
    const auto current = *editor->previewExactDetailParent(client::PreviewFrameRole::EditableTool);
    EXPECT_EQ(current.projection, original.projection);
    EXPECT_EQ(current.context.contentRevision, original.context.contentRevision);
    EXPECT_FALSE(editor->previewEditableSourceState().enabled);
    EXPECT_TRUE(editor->previewCropEditingState().enabled);
    const auto requests = pipeline->requests();
    const auto tool = std::find_if(requests.rbegin(), requests.rend(), [](const PreviewRequest& request) {
        return request.role == client::PreviewFrameRole::EditableTool;
    });
    ASSERT_NE(tool, requests.rend());
    EXPECT_EQ(tool->targetSize, QSize(470, 350));
    EXPECT_TRUE(types::isFullNormalizedCrop(tool->params.crop));
    EXPECT_EQ(editor->editorSnapshot().contentRevision, recipe.contentRevision);
    EXPECT_EQ(editor->editorSnapshot().dirty, recipe.dirty);
}

TEST_F(LocalMaskEditorTest, ExplicitCropDisableDuringViewportPendingDoesNotRestartConsumer)
{
    ASSERT_TRUE(editor->setPreviewCropEditing({true}).hasValue());
    ASSERT_TRUE(waitForMaskState(
        [&] { return editor->previewExactDetailParent(client::PreviewFrameRole::EditableTool).has_value(); }));
    int toolStarts = 0;
    QObject::connect(editor.get(), &EditorOrchestrator::previewCapturedStarted, editor.get(), [&](const auto& context) {
        if (context.role == client::PreviewFrameRole::EditableTool)
        {
            ++toolStarts;
        }
    });
    const auto original = *editor->previewExactDetailParent(client::PreviewFrameRole::Normal);
    ASSERT_TRUE(editor->setPreviewViewport({{470, 350}}).hasValue());
    ASSERT_TRUE(editor->setPreviewCropEditing({false}).hasValue());
    ASSERT_TRUE(waitForMaskState([&] {
        const auto parent = editor->previewExactDetailParent(client::PreviewFrameRole::Normal);
        return parent && parent->context.requestId != original.context.requestId;
    }));
    EXPECT_FALSE(editor->previewCropEditingState().enabled);
    EXPECT_FALSE(editor->previewEditableSourceState().enabled);
    EXPECT_FALSE(editor->previewExactDetailParent(client::PreviewFrameRole::EditableTool));
    EXPECT_EQ(toolStarts, 0);
}

TEST_F(LocalMaskEditorTest, ViewportReplacementKeepsBothConsumerChoicesAndSharedParent)
{
    ASSERT_TRUE(editor->setPreviewEditableSource({true}).hasValue());
    ASSERT_TRUE(waitForMaskState(
        [&] { return editor->previewExactDetailParent(client::PreviewFrameRole::EditableTool).has_value(); }));
    const auto original = *editor->previewExactDetailParent(client::PreviewFrameRole::EditableTool);
    ASSERT_TRUE(editor->setPreviewCropEditing({true}).hasValue());
    EXPECT_EQ(editor->previewExactDetailParent(client::PreviewFrameRole::EditableTool), original);
    ASSERT_TRUE(editor->setPreviewViewport({{470, 350}}).hasValue());
    EXPECT_TRUE(editor->previewCropEditingState().enabled);
    EXPECT_TRUE(editor->previewEditableSourceState().enabled);
    EXPECT_FALSE(editor->previewExactDetailParent(client::PreviewFrameRole::EditableTool));
    ASSERT_TRUE(waitForMaskState([&] {
        const auto parent = editor->previewExactDetailParent(client::PreviewFrameRole::EditableTool);
        return parent && parent->context.requestId != original.context.requestId;
    }));
    const auto current = *editor->previewExactDetailParent(client::PreviewFrameRole::EditableTool);
    EXPECT_EQ(current.projection, original.projection);
    ASSERT_TRUE(editor->setPreviewCropEditing({false}).hasValue());
    EXPECT_FALSE(editor->previewCropEditingState().enabled);
    EXPECT_TRUE(editor->previewEditableSourceState().enabled);
    EXPECT_EQ(editor->previewExactDetailParent(client::PreviewFrameRole::EditableTool), current);
    ASSERT_TRUE(editor->setPreviewEditableSource({false}).hasValue());
    EXPECT_FALSE(editor->previewExactDetailParent(client::PreviewFrameRole::EditableTool));
}

TEST_F(LocalMaskEditorTest, CropViewportRefreshFailureEndsConsumerAndDiscardsParent)
{
    ASSERT_TRUE(editor->setPreviewCropEditing({true}).hasValue());
    ASSERT_TRUE(waitForMaskState(
        [&] { return editor->previewExactDetailParent(client::PreviewFrameRole::EditableTool).has_value(); }));
    const auto content = editor->editorSnapshot().contentRevision;
    bool failed = false;
    QObject::connect(
        editor.get(), &EditorOrchestrator::previewCapturedTerminal, editor.get(), [&](const auto& terminal) {
            if (terminal.capturedContext && terminal.capturedContext->role == client::PreviewFrameRole::EditableTool &&
                terminal.state == client::PreviewTerminalState::Failed)
            {
                failed = true;
            }
        });
    pipeline->malformedGeometry = true;
    ASSERT_TRUE(editor->setPreviewViewport({{470, 350}}).hasValue());
    EXPECT_TRUE(editor->previewCropEditingState().enabled);
    ASSERT_TRUE(waitForMaskState([&] { return failed && !editor->previewCropEditingState().enabled; }));
    EXPECT_FALSE(editor->previewEditableSourceState().enabled);
    EXPECT_FALSE(editor->previewExactDetailParent(client::PreviewFrameRole::EditableTool));
    EXPECT_EQ(editor->editorSnapshot().contentRevision, content);
}

TEST_F(LocalMaskEditorTest, EditableSourceSurvivesOwnDraftAndViewportReplacementWithStableProjection)
{
    ASSERT_TRUE(editor->setPreviewEditableSource({true}).hasValue());
    ASSERT_TRUE(waitForMaskState(
        [&] { return editor->previewExactDetailParent(client::PreviewFrameRole::EditableTool).has_value(); }));
    const auto original = *editor->previewExactDetailParent(client::PreviewFrameRole::EditableTool);
    const auto edit = begin();
    ASSERT_TRUE(edit.hasValue());
    const auto draft = *edit.value().localMaskDraft;
    ASSERT_TRUE(editor->updateLocalMaskDraft({draft.sessionId, 0, draft.projectionId, std::nullopt, 0.5F}).hasValue());
    ASSERT_TRUE(editor->setPreviewViewport({{470, 350}}).hasValue());
    ASSERT_TRUE(waitForMaskState([&] {
        const auto parent = editor->previewExactDetailParent(client::PreviewFrameRole::EditableTool);
        return parent && parent->context.draftIdentity == client::PreviewDraftIdentity{draft.sessionId, 1};
    }));
    const auto parent = *editor->previewExactDetailParent(client::PreviewFrameRole::EditableTool);
    EXPECT_EQ(parent.projection.projectionId, original.projection.projectionId);
    EXPECT_NE(parent.context.requestId, original.context.requestId);
    EXPECT_TRUE(editor->previewEditableSourceState().enabled);
    EXPECT_FALSE(editor->previewCropEditingState().enabled);
    ASSERT_TRUE(editor->editorSnapshot().localMaskDraft);
    EXPECT_FALSE(editor->editorSnapshot().localMaskDraft->invalidated);
}

TEST_F(LocalMaskEditorTest, CoalescesLocalDraftBurstAndDropsPendingWorkAfterCancel)
{
    const auto started = begin();
    ASSERT_TRUE(started.hasValue());
    const auto draft = *started.value().localMaskDraft;
    for (const float ev : {0.1F, 0.2F, 0.3F})
    {
        const auto current = *editor->editorSnapshot().localMaskDraft;
        ASSERT_TRUE(editor
                        ->updateLocalMaskDraft(
                            {current.sessionId, current.draftRevision, current.projectionId, std::nullopt, ev})
                        .hasValue());
    }
    ASSERT_TRUE(waitForMaskState([&] {
        const auto requests = pipeline->requests();
        return std::any_of(requests.begin(), requests.end(), [&](const auto& request) {
            return request.photo.maskEditSessionId == draft.sessionId && request.photo.maskDraftRevision == 3;
        });
    }));
    const auto current = *editor->editorSnapshot().localMaskDraft;
    ASSERT_TRUE(
        editor
            ->updateLocalMaskDraft({current.sessionId, current.draftRevision, current.projectionId, std::nullopt, 0.4F})
            .hasValue());
    ASSERT_TRUE(editor->cancelLocalMaskEdit(draft.sessionId).hasValue());
    std::vector<client::PreviewCapturedContext> later;
    QObject observer;
    QObject::connect(editor.get(), &EditorOrchestrator::previewCapturedStarted, &observer, [&](const auto& context) {
        later.push_back(context);
    });
    ASSERT_TRUE(waitForMaskState([&] { return !later.empty(); }));
    QElapsedTimer settle;
    settle.start();
    while (settle.elapsed() < 150)
    {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        QThread::msleep(1);
    }
    for (const auto& context : later)
    {
        EXPECT_FALSE(context.draftIdentity);
    }
    EXPECT_FALSE(editor->editorSnapshot().localMaskDraft);
    EXPECT_FALSE(editor->editorSnapshot().dirty);
}

TEST_F(LocalMaskEditorTest, PublicSourceResolutionRejectsAvailableActiveDraftWithoutMutation)
{
    const auto started = begin();
    ASSERT_TRUE(started.hasValue());
    const auto original = editor->editorSnapshot();
    const auto replaced = catalog.acceptReplacement(client::AcceptReplacementCommand{{photoId.value}});
    ASSERT_TRUE(replaced.hasError());
    EXPECT_EQ(replaced.error().code, client::ClientErrorCode::Conflict);
    const auto relinked =
        catalog.relinkSource(client::RelinkSourceCommand{{photoId.value}, sourcePath.toUtf8().toStdString()});
    ASSERT_TRUE(relinked.hasError());
    EXPECT_EQ(relinked.error().code, client::ClientErrorCode::Conflict);
    const auto newPhoto = catalog.registerReplacementAsNew(client::RegisterReplacementAsNewCommand{{photoId.value}});
    ASSERT_TRUE(newPhoto.hasError());
    EXPECT_EQ(newPhoto.error().code, client::ClientErrorCode::Conflict);
    const auto after = editor->editorSnapshot();
    EXPECT_EQ(after.localMaskDraft, original.localMaskDraft);
    EXPECT_EQ(after.contentRevision, original.contentRevision);
    EXPECT_EQ(after.sourceFixedLocalMasks, original.sourceFixedLocalMasks);
    EXPECT_EQ(after.dirty, original.dirty);
}

}  // namespace
}  // namespace flexraw::core::orchestration
