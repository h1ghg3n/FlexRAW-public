#include <algorithm>
#include <functional>
#include <memory>
#include <optional>
#include <utility>

#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMutex>
#include <QMutexLocker>
#include <QPushButton>
#include <QSemaphore>
#include <QSettings>
#include <QSpinBox>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <QUuid>

#include <gtest/gtest.h>

#include "catalog_database.h"
#include "catalog_develop_repository.h"
#include "catalog_photo_repository.h"
#include "editor_client_projection.h"
#include "export_dialog.h"
#include "export_orchestrator.h"
#include "export_pipeline.h"
#include "qt_export_client_adapter.h"
#include "qt_export_settings_adapter.h"
#include "qt_worker_profile_settings_adapter.h"
#include "remote_export_execution_adapter.h"
#include "remote_render_executor.h"
#include "shared_storage_locator.h"

namespace flexraw::ui::export_
{
namespace
{

// 목적: graphical export test용 처리 가능한 Editor snapshot 생성
// 입력: sourcePath: fake pipeline에 전달할 source identity
// 출력: unsaved DevelopParams를 포함한 selected EditorState
[[nodiscard]] core::orchestration::EditorState makeEditorState(const QString& sourcePath)
{
    core::orchestration::EditorState state;
    state.hasSelection = true;
    state.source = {
        sourcePath,
        QStringLiteral("arw"),
        QFileInfo(sourcePath).fileName(),
        core::types::SupportedFileKind::Raw,
    };
    state.params.exposureEv = 1.25F;
    state.params.clarity = 0.2F;
    state.sourceProcessingAllowed = true;
    return state;
}

// 목적: GUI 전달 검증용 source-fixed 전체 recipe 생성
// 입력: exposureEv: global 노출값
// 출력: 유효한 basis와 committed mask 하나를 소유한 neutral snapshot
[[nodiscard]] core::client::ExportRecipeSnapshot makeRecipeSnapshot(float exposureEv)
{
    core::client::ExportRecipeSnapshot recipe;
    recipe.params.exposureEv = exposureEv;
    core::types::LocalMaskSourceBasis basis;
    basis.sha256.emplace();
    basis.width = 32;
    basis.height = 24;
    recipe.sourceFixedLocalMasks.sourceBasis = basis;
    core::types::LocalExposureMask mask;
    mask.id.bytes.back() = 1;
    mask.exposureEv = 0.75F;
    recipe.sourceFixedLocalMasks.masks.push_back(mask);
    return recipe;
}

// 목적: Remote export GUI fixture에 shared storage marker 생성
// 입력: rootPath/storageId: marker directory와 expected storage UUID
// 출력: schema 1 marker file write 성공 여부
[[nodiscard]] bool writeStorageMarker(const QString& rootPath, const QUuid& storageId)
{
    const QJsonObject marker{{QStringLiteral("schema"), 1},
                             {QStringLiteral("storage_id"), storageId.toString(QUuid::WithoutBraces)}};
    QFile file(QDir(rootPath).filePath(QString::fromLatin1(worker::client::SharedStorageMarkerFileName)));
    return file.open(QIODevice::WriteOnly) && file.write(QJsonDocument(marker).toJson(QJsonDocument::Compact)) > 0;
}

// 목적: Qt queued callback을 처리하며 비동기 UI 조건을 제한 시간 동안 대기
// 입력: predicate: 완료 조건, timeoutMilliseconds: 최대 대기 시간
// 출력: 제한 시간 안에 조건을 만족하면 true
[[nodiscard]] bool waitForCondition(const std::function<bool()>& predicate, const int timeoutMilliseconds = 5000)
{
    QElapsedTimer timer;
    timer.start();
    while (!predicate() && timer.elapsed() < timeoutMilliseconds)
    {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        QThread::msleep(1);
    }
    return predicate();
}

class RecordingExportPipeline final : public core::orchestration::IExportPipeline
{
public:
    // 목적: dialog가 제출한 single-file request를 thread-safe하게 기록하고 성공 처리
    // 입력: request: 검증할 request, cancellationToken: 미사용, progress: terminal 누적 상태 callback
    // 출력: request output path를 포함한 한 item 성공 report
    [[nodiscard]] core::orchestration::ExportPipelineResult execute(
        const core::orchestration::ExportRequest& request,
        const core::types::CancellationToken&,
        const core::orchestration::ExportProgressCallback& progress) const override
    {
        const auto fileRequest = std::get<core::orchestration::ExportFileRequest>(request);
        {
            QMutexLocker lock(&m_mutex);
            m_request = fileRequest;
        }
        progress({1, 1, 1, 0, fileRequest.source.path});
        core::orchestration::ExportReport report;
        report.totalCount = 1;
        report.succeededCount = 1;
        report.items.push_back({fileRequest.source.path, fileRequest.outputPath, true, {}});
        return core::orchestration::ExportPipelineResult::success(std::move(report));
    }

    // 목적: worker thread가 기록한 request snapshot 반환
    // 입력: 없음
    // 출력: execute 전이면 빈 optional, 실행 후면 ExportFileRequest 복사본
    [[nodiscard]] std::optional<core::orchestration::ExportFileRequest> request() const
    {
        QMutexLocker lock(&m_mutex);
        return m_request;
    }

private:
    mutable QMutex m_mutex;
    mutable std::optional<core::orchestration::ExportFileRequest> m_request;
};

class CancellableExportPipeline final : public core::orchestration::IExportPipeline
{
public:
    // 목적: cancellation test가 worker 실행 시작을 기다릴 수 있는 semaphore 노출
    // 입력: 없음
    // 출력: 시작 signal을 보유한 semaphore 참조
    [[nodiscard]] QSemaphore& started() noexcept
    {
        return m_started;
    }

    // 목적: cancellation token이 요청될 때까지 deterministic하게 대기
    // 입력: request/progress: 미사용, cancellationToken: 종료 조건
    // 출력: cancellation 확인 후 Cancelled 오류
    [[nodiscard]] core::orchestration::ExportPipelineResult execute(
        const core::orchestration::ExportRequest&,
        const core::types::CancellationToken& cancellationToken,
        const core::orchestration::ExportProgressCallback&) const override
    {
        m_started.release();
        while (!cancellationToken.isCancellationRequested())
        {
            QThread::msleep(1);
        }
        return core::orchestration::ExportPipelineResult::failure(
            {core::types::ErrorCode::Cancelled, QStringLiteral("Fake export cancelled.")});
    }

private:
    mutable QSemaphore m_started;
};

class RecordingItemListPipeline final : public core::orchestration::IExportPipeline
{
public:
    // 목적: optional source 하나를 domain failure로 반환하는 item-list test pipeline 생성
    // 입력: failedSourcePath: 실패시킬 source path 또는 성공-only test용 빈 값
    // 출력: source별 request와 mixed terminal을 기록하는 pipeline
    explicit RecordingItemListPipeline(QString failedSourcePath = {}) : m_failedSourcePath(std::move(failedSourcePath))
    {}

    // 목적: 명시적 item-list request를 Orchestrator scheduling용 prepared item으로 변환
    // 입력: request: ExportItemListRequest, cancellationToken: test에서 미사용
    // 출력: 전달 순서를 보존한 PreparedExport 또는 잘못된 request 오류
    [[nodiscard]] core::orchestration::ExportPreparationResult prepare(
        const core::orchestration::ExportRequest& request, const core::types::CancellationToken&) const override
    {
        const auto* itemList = std::get_if<core::orchestration::ExportItemListRequest>(&request);
        if (itemList == nullptr)
        {
            return core::orchestration::ExportPreparationResult::failure(
                {core::types::ErrorCode::InvalidArgument, QStringLiteral("Expected an item-list request.")});
        }

        core::orchestration::PreparedExport prepared;
        for (const core::orchestration::ExportFileRequest& item : itemList->items)
        {
            prepared.items.push_back({item, {}});
        }
        return core::orchestration::ExportPreparationResult::success(std::move(prepared));
    }

    // 목적: scheduler가 실행한 item별 request를 thread-safe하게 기록
    // 입력: item: output 표에서 조립된 immutable request, cancellationToken: 미사용
    // 출력: 같은 source/output identity의 성공 item result
    [[nodiscard]] core::orchestration::ExportItemResult executeItem(
        const core::orchestration::PreparedExportItem& item, const core::types::CancellationToken&) const override
    {
        {
            QMutexLocker lock(&m_mutex);
            m_requests.push_back(item.request);
        }
        if (item.request.source.path == m_failedSourcePath)
        {
            return {item.request.source.path,
                    item.request.outputPath,
                    false,
                    {core::types::ErrorCode::PermissionDenied, QStringLiteral("Sensitive pipeline diagnostic.")},
                    core::orchestration::ExportItemFailureKind::Eligibility};
        }
        return {item.request.source.path, item.request.outputPath, true, {}};
    }

    // 목적: pure virtual compatibility 경로를 test에서 사용하지 않는 failure로 구현
    // 입력: request/cancellationToken/progress: 미사용
    // 출력: 잘못된 직접 호출을 식별하는 failure
    [[nodiscard]] core::orchestration::ExportPipelineResult execute(
        const core::orchestration::ExportRequest&,
        const core::types::CancellationToken&,
        const core::orchestration::ExportProgressCallback&) const override
    {
        return core::orchestration::ExportPipelineResult::failure(
            {core::types::ErrorCode::Unknown, QStringLiteral("Direct execution is not expected.")});
    }

    // 목적: worker thread들이 기록한 item request snapshot 반환
    // 입력: 없음
    // 출력: 실행 완료 시점까지 기록된 request 목록
    [[nodiscard]] QVector<core::orchestration::ExportFileRequest> requests() const
    {
        QMutexLocker lock(&m_mutex);
        return m_requests;
    }

private:
    QString m_failedSourcePath;
    mutable QMutex m_mutex;
    mutable QVector<core::orchestration::ExportFileRequest> m_requests;
};

class RecordingRemoteExecutor final : public worker::client::IRemoteRenderExecutor
{
public:
    // 목적: Remote export dialog가 제출한 endpoint/request를 기록하고 성공 결과 반환
    // 입력: endpoint/request: 검증할 remote snapshot, cancellationToken: 미사용
    // 출력: wire-relative artifact path를 포함한 성공 result
    [[nodiscard]] worker::client::RemoteRenderResult execute(const worker::client::RemoteRenderEndpoint& endpoint,
                                                             const worker::client::RemoteRenderRequest& request,
                                                             const core::types::CancellationToken&) const override
    {
        return recordSuccessfulExecution(endpoint, request);
    }

    // 목적: Remote placement test에서 Worker acceptance를 publish한 뒤 성공 결과 기록
    // 입력: endpoint/request: 검증할 snapshot, cancellationToken: 미사용, accepted: ownership callback
    // 출력: wire-relative artifact path를 포함한 성공 result
    [[nodiscard]] worker::client::RemoteRenderResult execute(
        const worker::client::RemoteRenderEndpoint& endpoint,
        const worker::client::RemoteRenderRequest& request,
        const core::types::CancellationToken&,
        const worker::client::RemoteRenderAcceptedCallback& accepted) const override
    {
        if (accepted)
        {
            accepted();
        }
        return recordSuccessfulExecution(endpoint, request);
    }

    // 목적: worker thread가 기록한 endpoint snapshot 반환
    // 입력: 없음
    // 출력: execute 전이면 빈 optional, 실행 후면 endpoint 복사본
    [[nodiscard]] std::optional<worker::client::RemoteRenderEndpoint> endpoint() const
    {
        QMutexLocker lock(&m_mutex);
        return m_endpoint;
    }

    // 목적: worker thread가 기록한 wire request snapshot 반환
    // 입력: 없음
    // 출력: execute 전이면 빈 optional, 실행 후면 request 복사본
    [[nodiscard]] std::optional<worker::client::RemoteRenderRequest> request() const
    {
        QMutexLocker lock(&m_mutex);
        return m_request;
    }

private:
    // 목적: endpoint/request를 thread-safe하게 기록하고 deterministic 성공 결과 생성
    // 입력: endpoint/request: Remote adapter가 전달한 wire snapshot
    // 출력: wire-relative output artifact를 포함한 성공 result
    [[nodiscard]] worker::client::RemoteRenderResult recordSuccessfulExecution(
        const worker::client::RemoteRenderEndpoint& endpoint, const worker::client::RemoteRenderRequest& request) const
    {
        QMutexLocker lock(&m_mutex);
        m_endpoint = endpoint;
        m_request = request;
        core::render::ResolvedRenderResult result;
        result.artifact.outputPath = request.outputRelativePath;
        result.artifact.byteSize = 123;
        return worker::client::RemoteRenderResult::success(std::move(result));
    }
    mutable QMutex m_mutex;
    mutable std::optional<worker::client::RemoteRenderEndpoint> m_endpoint;
    mutable std::optional<worker::client::RemoteRenderRequest> m_request;
};

TEST(ExportDialogTest, SubmitsCurrentEditorStateAndPersistsSuccessfulOptions)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const QString sourcePath = QDir(directory.path()).filePath(QStringLiteral("current.arw"));
    const QString outputPath = QDir(directory.path()).filePath(QStringLiteral("current-output.png"));
    QSettings settings(QDir(directory.path()).filePath(QStringLiteral("settings.ini")), QSettings::IniFormat);
    auto pipeline = std::make_unique<RecordingExportPipeline>();
    RecordingExportPipeline* const pipelineProbe = pipeline.get();
    core::orchestration::ExportOrchestrator orchestrator(std::move(pipeline));
    const core::orchestration::EditorState editorState = makeEditorState(sourcePath);
    settings::QtWorkerProfileSettingsAdapter workerProfiles(settings);
    settings::QtExportSettingsAdapter exportDefaults(settings);
    QtExportClientAdapter exportAdapter(orchestrator, workerProfiles);
    ExportDialog dialog(exportAdapter, exportAdapter, editorState, workerProfiles, exportDefaults);

    QLineEdit* outputPathEdit = dialog.findChild<QLineEdit*>(QStringLiteral("exportOutputPathEdit"));
    QComboBox* formatCombo = dialog.findChild<QComboBox*>(QStringLiteral("exportFormatCombo"));
    QSpinBox* pngCompression = dialog.findChild<QSpinBox*>(QStringLiteral("exportPngCompressionSpinBox"));
    QSpinBox* maximumDimension = dialog.findChild<QSpinBox*>(QStringLiteral("exportMaximumDimensionSpinBox"));
    QComboBox* colorSpace = dialog.findChild<QComboBox*>(QStringLiteral("exportColorSpaceCombo"));
    QCheckBox* metadata = dialog.findChild<QCheckBox*>(QStringLiteral("exportMetadataCheckBox"));
    QPushButton* exportButton = dialog.findChild<QPushButton*>(QStringLiteral("exportStartButton"));
    QLabel* statusLabel = dialog.findChild<QLabel*>(QStringLiteral("exportStatusLabel"));
    ASSERT_NE(nullptr, outputPathEdit);
    ASSERT_NE(nullptr, formatCombo);
    ASSERT_NE(nullptr, pngCompression);
    ASSERT_NE(nullptr, maximumDimension);
    ASSERT_NE(nullptr, colorSpace);
    ASSERT_NE(nullptr, metadata);
    ASSERT_NE(nullptr, exportButton);
    ASSERT_NE(nullptr, statusLabel);

    outputPathEdit->setText(outputPath);
    formatCombo->setCurrentIndex(formatCombo->findData(static_cast<int>(core::export_::RasterExportFormat::Png)));
    pngCompression->setValue(3);
    maximumDimension->setValue(2048);
    colorSpace->setCurrentIndex(
        colorSpace->findData(static_cast<int>(core::export_::RasterOutputColorSpace::DisplayP3)));
    metadata->setChecked(false);
    QEventLoop eventLoop;
    QTimer::singleShot(5000, &eventLoop, &QEventLoop::quit);
    QObject::connect(
        &orchestrator, &core::orchestration::ExportOrchestrator::exportCompleted, &eventLoop, &QEventLoop::quit);

    exportButton->click();
    eventLoop.exec();
    ASSERT_TRUE(waitForCondition(
        [&] { return statusLabel->text().contains(QStringLiteral("completed"), Qt::CaseInsensitive); }));

    const std::optional<core::orchestration::ExportFileRequest> recorded = pipelineProbe->request();
    ASSERT_TRUE(recorded.has_value());
    EXPECT_EQ(sourcePath, recorded->source.path);
    ASSERT_TRUE(recorded->developParams.has_value());
    EXPECT_EQ(editorState.params, *recorded->developParams);
    EXPECT_FALSE(recorded->recipeOverride.has_value());
    EXPECT_TRUE(recorded->catalogPath.isEmpty());
    EXPECT_EQ(QFileInfo(outputPath).absoluteFilePath(), recorded->outputPath);
    EXPECT_EQ(core::export_::RasterExportFormat::Png, recorded->options.format);
    EXPECT_EQ(3, recorded->options.pngCompression);
    EXPECT_EQ(2048, recorded->options.maximumDimension);
    EXPECT_EQ(core::export_::RasterOutputColorSpace::DisplayP3, recorded->options.outputColorSpace);
    EXPECT_FALSE(recorded->options.includeMetadata);
    EXPECT_TRUE(statusLabel->text().contains(QStringLiteral("completed"), Qt::CaseInsensitive));
    EXPECT_FALSE(exportButton->isEnabled());

    const core::client::ExportDefaultsResult restored = exportDefaults.exportDefaults();
    ASSERT_TRUE(restored.hasValue());
    EXPECT_EQ(core::client::ExportRasterFormat::Png, restored.value().rasterOptions.format);
    EXPECT_EQ(recorded->options.pngCompression, restored.value().rasterOptions.pngCompression);
    EXPECT_EQ(recorded->options.maximumDimension, restored.value().rasterOptions.maximumDimension);
    EXPECT_EQ(core::client::ExportOutputColorSpace::DisplayP3, restored.value().rasterOptions.outputColorSpace);
    EXPECT_EQ(recorded->options.includeMetadata, restored.value().rasterOptions.includeMetadata);
}

TEST(ExportDialogTest, OwnsPendingRecipeWhenEditorAndStoredCatalogRecipeChangeAfterOpen)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const QString sourcePath = QDir(directory.path()).filePath(QStringLiteral("current.arw"));
    const QString catalogPath = QDir(directory.path()).filePath(QStringLiteral("catalog.db"));
    const auto opened = core::catalog::CatalogDatabase::open(catalogPath);
    ASSERT_TRUE(opened.hasValue());
    core::catalog::CatalogPhotoRepository photos(*opened.value());
    const auto state = makeEditorState(sourcePath);
    ASSERT_TRUE(photos.upsert({{state.source, core::types::FileScanStatus::Ready}}).hasValue());
    const auto photo = photos.findBySourcePath(sourcePath);
    ASSERT_TRUE(photo.hasValue());
    ASSERT_TRUE(photo.value().has_value());
    core::catalog::CatalogDevelopRepository stored(*opened.value());
    core::types::DevelopRecipe storedRecipe;
    storedRecipe.params.exposureEv = -1.0F;
    const auto initialSave = stored.saveRecipeState(photo.value()->id, storedRecipe, 0);
    ASSERT_TRUE(initialSave.hasValue());

    auto editorSnapshot = core::orchestration::toClientEditorSnapshot(state, false);
    editorSnapshot.sourceFixedLocalMasks = makeRecipeSnapshot(0.0F).sourceFixedLocalMasks;
    editorSnapshot.dirty = true;
    editorSnapshot.persistenceState = core::client::EditorPersistenceState::Pending;
    const core::client::ExportRecipeSnapshot expected{editorSnapshot.params, editorSnapshot.sourceFixedLocalMasks};
    QVector<ExportDialogSource> sources{{state.source, catalogPath, state.params, false, expected}};
    QSettings settings(QDir(directory.path()).filePath(QStringLiteral("settings.ini")), QSettings::IniFormat);
    auto pipeline = std::make_unique<RecordingExportPipeline>();
    auto* const probe = pipeline.get();
    core::orchestration::ExportOrchestrator orchestrator(std::move(pipeline));
    settings::QtWorkerProfileSettingsAdapter profiles(settings);
    settings::QtExportSettingsAdapter defaults(settings);
    QtExportClientAdapter adapter(orchestrator, profiles);
    ExportDialog dialog(adapter, adapter, sources, profiles, defaults);

    editorSnapshot.params.exposureEv = 3.0F;
    editorSnapshot.sourceFixedLocalMasks = {};
    sources.front().recipeOverride = core::client::ExportRecipeSnapshot{editorSnapshot.params, {}};
    storedRecipe.params.exposureEv = -2.0F;
    const auto changedSave = stored.saveRecipeState(photo.value()->id, storedRecipe, initialSave.value().revision);
    ASSERT_TRUE(changedSave.hasValue());
    auto* const output = dialog.findChild<QLineEdit*>(QStringLiteral("exportOutputPathEdit"));
    auto* const button = dialog.findChild<QPushButton*>(QStringLiteral("exportStartButton"));
    auto* const status = dialog.findChild<QLabel*>(QStringLiteral("exportStatusLabel"));
    ASSERT_NE(nullptr, output);
    ASSERT_NE(nullptr, button);
    ASSERT_NE(nullptr, status);
    output->setText(QDir(directory.path()).filePath(QStringLiteral("result.jpg")));
    button->click();
    ASSERT_TRUE(waitForCondition([&] { return status->text().contains(QStringLiteral("completed")); }));

    const auto request = probe->request();
    ASSERT_TRUE(request.has_value());
    EXPECT_EQ(catalogPath, request->catalogPath);
    EXPECT_FALSE(request->developParams.has_value());
    ASSERT_TRUE(request->recipeOverride.has_value());
    EXPECT_EQ(state.params, request->recipeOverride->params);
    EXPECT_EQ(expected.sourceFixedLocalMasks, request->recipeOverride->localMasks);
    const auto afterExport = stored.loadRecipeState(photo.value()->id);
    ASSERT_TRUE(afterExport.hasValue());
    ASSERT_TRUE(afterExport.value().has_value());
    EXPECT_EQ(changedSave.value().revision, afterExport.value()->revision);
    EXPECT_EQ(-2.0F, afterExport.value()->recipe.params.exposureEv);
    EXPECT_TRUE(afterExport.value()->recipe.localMasks.masks.empty());
}

TEST(ExportDialogTest, ItemListForwardsWholeRecipeExplicitClearAndAbsentWithoutGlobalConflict)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const QString catalogPath = QDir(directory.path()).filePath(QStringLiteral("catalog.db"));
    const auto first = makeEditorState(QDir(directory.path()).filePath(QStringLiteral("first.arw")));
    const auto second = makeEditorState(QDir(directory.path()).filePath(QStringLiteral("second.arw")));
    const auto third = makeEditorState(QDir(directory.path()).filePath(QStringLiteral("third.arw")));
    const auto nonempty = makeRecipeSnapshot(1.5F);
    const core::client::ExportRecipeSnapshot empty{makeRecipeSnapshot(-0.5F).params, {}};
    QVector<ExportDialogSource> sources{
        {first.source, catalogPath, first.params, false, nonempty},
        {second.source, catalogPath, second.params, false, empty},
        {third.source, catalogPath, {}, false, {}},
    };
    QSettings settings(QDir(directory.path()).filePath(QStringLiteral("settings.ini")), QSettings::IniFormat);
    auto pipeline = std::make_unique<RecordingItemListPipeline>();
    auto* const probe = pipeline.get();
    core::orchestration::ExportOrchestrator orchestrator(std::move(pipeline));
    settings::QtWorkerProfileSettingsAdapter profiles(settings);
    settings::QtExportSettingsAdapter defaults(settings);
    QtExportClientAdapter adapter(orchestrator, profiles);
    ExportDialog dialog(adapter, adapter, std::move(sources), profiles, defaults);
    auto* const button = dialog.findChild<QPushButton*>(QStringLiteral("exportStartButton"));
    auto* const status = dialog.findChild<QLabel*>(QStringLiteral("exportStatusLabel"));
    ASSERT_NE(nullptr, button);
    ASSERT_NE(nullptr, status);
    button->click();
    ASSERT_TRUE(waitForCondition([&] { return status->text().contains(QStringLiteral("completed")); }));
    auto requests = probe->requests();
    ASSERT_EQ(3, requests.size());
    std::sort(requests.begin(), requests.end(), [](const auto& left, const auto& right) {
        return left.source.path < right.source.path;
    });

    for (const auto& request : requests)
    {
        EXPECT_EQ(catalogPath, request.catalogPath);
        EXPECT_FALSE(request.developParams.has_value());
    }
    ASSERT_TRUE(requests.at(0).recipeOverride.has_value());
    EXPECT_FLOAT_EQ(1.5F, requests.at(0).recipeOverride->params.exposureEv);
    EXPECT_EQ(nonempty.sourceFixedLocalMasks, requests.at(0).recipeOverride->localMasks);
    ASSERT_TRUE(requests.at(1).recipeOverride.has_value());
    EXPECT_FLOAT_EQ(-0.5F, requests.at(1).recipeOverride->params.exposureEv);
    EXPECT_TRUE(requests.at(1).recipeOverride->localMasks.masks.empty());
    EXPECT_FALSE(requests.at(2).recipeOverride.has_value());
}

TEST(ExportDialogTest, ShowsSelectedPhotosAsOutputRowsAndSubmitsOneItemList)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const QString firstSource = QDir(directory.path()).filePath(QStringLiteral("first.arw"));
    const QString secondSource = QDir(directory.path()).filePath(QStringLiteral("second.arw"));
    const QString firstOutput = QDir(directory.path()).filePath(QStringLiteral("first-result.jpg"));
    const QString secondOutput = QDir(directory.path()).filePath(QStringLiteral("second-result.jpg"));
    QSettings settings(QDir(directory.path()).filePath(QStringLiteral("settings.ini")), QSettings::IniFormat);
    auto pipeline = std::make_unique<RecordingItemListPipeline>();
    RecordingItemListPipeline* const pipelineProbe = pipeline.get();
    core::orchestration::ExportOrchestrator orchestrator(std::move(pipeline));
    QVector<ExportDialogSource> sources{
        {makeEditorState(firstSource).source, {}, core::types::DevelopParams{}},
        {makeEditorState(secondSource).source, {}, core::types::DevelopParams{}},
    };
    settings::QtWorkerProfileSettingsAdapter workerProfiles(settings);
    settings::QtExportSettingsAdapter exportDefaults(settings);
    QtExportClientAdapter exportAdapter(orchestrator, workerProfiles);
    ExportDialog dialog(exportAdapter, exportAdapter, std::move(sources), workerProfiles, exportDefaults);

    QTableWidget* outputTable = dialog.findChild<QTableWidget*>(QStringLiteral("exportOutputTable"));
    QLineEdit* firstOutputEdit = dialog.findChild<QLineEdit*>(QStringLiteral("exportOutputPathEdit"));
    QLineEdit* secondOutputEdit = dialog.findChild<QLineEdit*>(QStringLiteral("exportOutputPathEdit2"));
    QPushButton* exportButton = dialog.findChild<QPushButton*>(QStringLiteral("exportStartButton"));
    QLabel* statusLabel = dialog.findChild<QLabel*>(QStringLiteral("exportStatusLabel"));
    ASSERT_NE(nullptr, outputTable);
    ASSERT_NE(nullptr, firstOutputEdit);
    ASSERT_NE(nullptr, secondOutputEdit);
    ASSERT_NE(nullptr, exportButton);
    ASSERT_NE(nullptr, statusLabel);
    ASSERT_EQ(2, outputTable->rowCount());
    ASSERT_EQ(3, outputTable->columnCount());
    EXPECT_EQ(QStringLiteral("first.arw"), outputTable->item(0, 0)->text());
    EXPECT_EQ(QStringLiteral("second.arw"), outputTable->item(1, 0)->text());

    firstOutputEdit->setText(firstOutput);
    secondOutputEdit->setText(secondOutput);
    exportButton->click();

    ASSERT_TRUE(waitForCondition([&] { return pipelineProbe->requests().size() == 2; }));
    ASSERT_TRUE(waitForCondition(
        [&] { return statusLabel->text().contains(QStringLiteral("completed"), Qt::CaseInsensitive); }));
    QVector<core::orchestration::ExportFileRequest> requests = pipelineProbe->requests();
    std::sort(requests.begin(), requests.end(), [](const auto& left, const auto& right) {
        return left.source.path < right.source.path;
    });
    EXPECT_EQ(QFileInfo(firstOutput).absoluteFilePath(), requests.at(0).outputPath);
    EXPECT_EQ(QFileInfo(secondOutput).absoluteFilePath(), requests.at(1).outputPath);
    EXPECT_TRUE(statusLabel->text().contains(QStringLiteral("2 files"), Qt::CaseInsensitive));
    EXPECT_TRUE(outputTable->item(0, 2)->text().contains(QStringLiteral("succeeded"), Qt::CaseInsensitive));
    EXPECT_TRUE(outputTable->item(1, 2)->text().contains(QStringLiteral("succeeded"), Qt::CaseInsensitive));
}

TEST(ExportDialogTest, ShowsSkippedSelectionCountAndReason)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const QString sourcePath = QDir(directory.path()).filePath(QStringLiteral("available.arw"));
    QSettings settings(QDir(directory.path()).filePath(QStringLiteral("settings.ini")), QSettings::IniFormat);
    core::orchestration::ExportOrchestrator orchestrator(std::make_unique<RecordingExportPipeline>());
    settings::QtWorkerProfileSettingsAdapter workerProfiles(settings);
    settings::QtExportSettingsAdapter exportDefaults(settings);
    QtExportClientAdapter exportAdapter(orchestrator, workerProfiles);
    QVector<ExportDialogSource> sources{{makeEditorState(sourcePath).source, {}, core::types::DevelopParams{}}};
    ExportDialog dialog(exportAdapter, exportAdapter, std::move(sources), workerProfiles, exportDefaults, nullptr, 2);

    QLabel* sourceLabel = dialog.findChild<QLabel*>(QStringLiteral("exportSourceLabel"));

    ASSERT_NE(nullptr, sourceLabel);
    EXPECT_TRUE(sourceLabel->text().contains(QStringLiteral("2")));
    EXPECT_TRUE(sourceLabel->text().contains(QStringLiteral("skipped"), Qt::CaseInsensitive));
    EXPECT_TRUE(sourceLabel->text().contains(QStringLiteral("unavailable"), Qt::CaseInsensitive));
}

TEST(ExportDialogTest, ShowsMixedItemResultsOnMatchingRowsWithoutTechnicalDetails)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const QString firstSource = QDir(directory.path()).filePath(QStringLiteral("first.arw"));
    const QString secondSource = QDir(directory.path()).filePath(QStringLiteral("second.arw"));
    const QString firstOutput = QDir(directory.path()).filePath(QStringLiteral("first-result.jpg"));
    const QString secondOutput = QDir(directory.path()).filePath(QStringLiteral("second-result.jpg"));
    QSettings settings(QDir(directory.path()).filePath(QStringLiteral("settings.ini")), QSettings::IniFormat);
    auto pipeline = std::make_unique<RecordingItemListPipeline>(secondSource);
    core::orchestration::ExportOrchestrator orchestrator(std::move(pipeline));
    QVector<ExportDialogSource> sources{
        {makeEditorState(firstSource).source, {}, core::types::DevelopParams{}},
        {makeEditorState(secondSource).source, {}, core::types::DevelopParams{}},
    };
    settings::QtWorkerProfileSettingsAdapter workerProfiles(settings);
    settings::QtExportSettingsAdapter exportDefaults(settings);
    QtExportClientAdapter exportAdapter(orchestrator, workerProfiles);
    ExportDialog dialog(exportAdapter, exportAdapter, std::move(sources), workerProfiles, exportDefaults);
    QTableWidget* outputTable = dialog.findChild<QTableWidget*>(QStringLiteral("exportOutputTable"));
    QLineEdit* firstOutputEdit = dialog.findChild<QLineEdit*>(QStringLiteral("exportOutputPathEdit"));
    QLineEdit* secondOutputEdit = dialog.findChild<QLineEdit*>(QStringLiteral("exportOutputPathEdit2"));
    QPushButton* exportButton = dialog.findChild<QPushButton*>(QStringLiteral("exportStartButton"));
    QLabel* statusLabel = dialog.findChild<QLabel*>(QStringLiteral("exportStatusLabel"));
    ASSERT_NE(nullptr, outputTable);
    ASSERT_NE(nullptr, firstOutputEdit);
    ASSERT_NE(nullptr, secondOutputEdit);
    ASSERT_NE(nullptr, exportButton);
    ASSERT_NE(nullptr, statusLabel);
    firstOutputEdit->setText(firstOutput);
    secondOutputEdit->setText(secondOutput);

    exportButton->click();

    ASSERT_TRUE(
        waitForCondition([&] { return statusLabel->text().contains(QStringLiteral("failed"), Qt::CaseInsensitive); }));
    const QString succeededText = outputTable->item(0, 2)->text();
    const QString failedText = outputTable->item(1, 2)->text();
    EXPECT_TRUE(succeededText.contains(QStringLiteral("succeeded"), Qt::CaseInsensitive));
    EXPECT_TRUE(failedText.contains(QStringLiteral("failed"), Qt::CaseInsensitive));
    EXPECT_TRUE(failedText.contains(QStringLiteral("eligible"), Qt::CaseInsensitive));
    EXPECT_FALSE(failedText.contains(QStringLiteral("Sensitive pipeline diagnostic.")));
}

TEST(ExportDialogTest, LocalizesSingleOutputPathValidationWithoutCoreMessage)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const QString sourcePath = QDir(directory.path()).filePath(QStringLiteral("current.arw"));
    const QString invalidOutput = QDir(directory.path()).filePath(QStringLiteral("missing-folder/single-output.jpg"));
    QSettings settings(QDir(directory.path()).filePath(QStringLiteral("settings.ini")), QSettings::IniFormat);
    core::orchestration::ExportOrchestrator orchestrator(std::make_unique<RecordingExportPipeline>());
    settings::QtWorkerProfileSettingsAdapter workerProfiles(settings);
    settings::QtExportSettingsAdapter exportDefaults(settings);
    QtExportClientAdapter exportAdapter(orchestrator, workerProfiles);
    ExportDialog dialog(exportAdapter, exportAdapter, makeEditorState(sourcePath), workerProfiles, exportDefaults);
    QLineEdit* outputPathEdit = dialog.findChild<QLineEdit*>(QStringLiteral("exportOutputPathEdit"));
    QPushButton* exportButton = dialog.findChild<QPushButton*>(QStringLiteral("exportStartButton"));
    QLabel* statusLabel = dialog.findChild<QLabel*>(QStringLiteral("exportStatusLabel"));
    ASSERT_NE(nullptr, outputPathEdit);
    ASSERT_NE(nullptr, exportButton);
    ASSERT_NE(nullptr, statusLabel);
    outputPathEdit->setText(invalidOutput);

    exportButton->click();

    EXPECT_TRUE(statusLabel->text().contains(QStringLiteral("output folder does not exist"), Qt::CaseInsensitive));
    EXPECT_FALSE(statusLabel->text().contains(QStringLiteral("Raster export parent directory")));
}

TEST(ExportDialogTest, LocalizesItemListOutputPathValidationWithoutCoreMessage)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const QString firstSource = QDir(directory.path()).filePath(QStringLiteral("first.arw"));
    const QString secondSource = QDir(directory.path()).filePath(QStringLiteral("second.arw"));
    const QString invalidOutput = QDir(directory.path()).filePath(QStringLiteral("missing-folder/first-output.jpg"));
    QSettings settings(QDir(directory.path()).filePath(QStringLiteral("settings.ini")), QSettings::IniFormat);
    core::orchestration::ExportOrchestrator orchestrator(std::make_unique<RecordingItemListPipeline>());
    QVector<ExportDialogSource> sources{
        {makeEditorState(firstSource).source, {}, core::types::DevelopParams{}},
        {makeEditorState(secondSource).source, {}, core::types::DevelopParams{}},
    };
    settings::QtWorkerProfileSettingsAdapter workerProfiles(settings);
    settings::QtExportSettingsAdapter exportDefaults(settings);
    QtExportClientAdapter exportAdapter(orchestrator, workerProfiles);
    ExportDialog dialog(exportAdapter, exportAdapter, std::move(sources), workerProfiles, exportDefaults);
    QLineEdit* firstOutputEdit = dialog.findChild<QLineEdit*>(QStringLiteral("exportOutputPathEdit"));
    QPushButton* exportButton = dialog.findChild<QPushButton*>(QStringLiteral("exportStartButton"));
    QLabel* statusLabel = dialog.findChild<QLabel*>(QStringLiteral("exportStatusLabel"));
    ASSERT_NE(nullptr, firstOutputEdit);
    ASSERT_NE(nullptr, exportButton);
    ASSERT_NE(nullptr, statusLabel);
    firstOutputEdit->setText(invalidOutput);

    exportButton->click();

    EXPECT_TRUE(statusLabel->text().contains(QStringLiteral("output folder does not exist"), Qt::CaseInsensitive));
    EXPECT_FALSE(statusLabel->text().contains(QStringLiteral("Raster export parent directory")));
}

TEST(ExportDialogTest, SwitchesFormatSpecificControlsAndOutputExtension)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const QString sourcePath = QDir(directory.path()).filePath(QStringLiteral("current.arw"));
    QSettings settings(QDir(directory.path()).filePath(QStringLiteral("settings.ini")), QSettings::IniFormat);
    core::orchestration::ExportOrchestrator orchestrator(std::make_unique<RecordingExportPipeline>());
    settings::QtWorkerProfileSettingsAdapter workerProfiles(settings);
    settings::QtExportSettingsAdapter exportDefaults(settings);
    QtExportClientAdapter exportAdapter(orchestrator, workerProfiles);
    ExportDialog dialog(exportAdapter, exportAdapter, makeEditorState(sourcePath), workerProfiles, exportDefaults);
    QLineEdit* outputPathEdit = dialog.findChild<QLineEdit*>(QStringLiteral("exportOutputPathEdit"));
    QComboBox* formatCombo = dialog.findChild<QComboBox*>(QStringLiteral("exportFormatCombo"));
    QSpinBox* jpegQuality = dialog.findChild<QSpinBox*>(QStringLiteral("exportJpegQualitySpinBox"));
    QSpinBox* pngCompression = dialog.findChild<QSpinBox*>(QStringLiteral("exportPngCompressionSpinBox"));
    QComboBox* tiffCompression = dialog.findChild<QComboBox*>(QStringLiteral("exportTiffCompressionCombo"));
    ASSERT_NE(nullptr, outputPathEdit);
    ASSERT_NE(nullptr, formatCombo);
    ASSERT_NE(nullptr, jpegQuality);
    ASSERT_NE(nullptr, pngCompression);
    ASSERT_NE(nullptr, tiffCompression);
    EXPECT_FALSE(jpegQuality->isHidden());
    EXPECT_TRUE(pngCompression->isHidden());
    EXPECT_TRUE(tiffCompression->isHidden());

    formatCombo->setCurrentIndex(formatCombo->findData(static_cast<int>(core::export_::RasterExportFormat::Png)));

    EXPECT_TRUE(outputPathEdit->text().endsWith(QStringLiteral(".png"), Qt::CaseInsensitive));
    EXPECT_TRUE(jpegQuality->isHidden());
    EXPECT_FALSE(pngCompression->isHidden());
    EXPECT_TRUE(tiffCompression->isHidden());

    formatCombo->setCurrentIndex(formatCombo->findData(static_cast<int>(core::export_::RasterExportFormat::Tiff)));

    EXPECT_TRUE(outputPathEdit->text().endsWith(QStringLiteral(".tif"), Qt::CaseInsensitive));
    EXPECT_TRUE(jpegQuality->isHidden());
    EXPECT_TRUE(pngCompression->isHidden());
    EXPECT_FALSE(tiffCompression->isHidden());
}

TEST(ExportDialogTest, CancelsActiveRequestAndAllowsRetry)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const QString sourcePath = QDir(directory.path()).filePath(QStringLiteral("current.arw"));
    const QString outputPath = QDir(directory.path()).filePath(QStringLiteral("current-output.jpg"));
    QSettings settings(QDir(directory.path()).filePath(QStringLiteral("settings.ini")), QSettings::IniFormat);
    auto pipeline = std::make_unique<CancellableExportPipeline>();
    CancellableExportPipeline* const pipelineProbe = pipeline.get();
    core::orchestration::ExportOrchestrator orchestrator(std::move(pipeline));
    settings::QtWorkerProfileSettingsAdapter workerProfiles(settings);
    settings::QtExportSettingsAdapter exportDefaults(settings);
    QtExportClientAdapter exportAdapter(orchestrator, workerProfiles);
    ExportDialog dialog(exportAdapter, exportAdapter, makeEditorState(sourcePath), workerProfiles, exportDefaults);
    QLineEdit* outputPathEdit = dialog.findChild<QLineEdit*>(QStringLiteral("exportOutputPathEdit"));
    QPushButton* exportButton = dialog.findChild<QPushButton*>(QStringLiteral("exportStartButton"));
    QPushButton* cancelButton = dialog.findChild<QPushButton*>(QStringLiteral("exportCancelButton"));
    QLabel* statusLabel = dialog.findChild<QLabel*>(QStringLiteral("exportStatusLabel"));
    QTableWidget* outputTable = dialog.findChild<QTableWidget*>(QStringLiteral("exportOutputTable"));
    ASSERT_NE(nullptr, outputPathEdit);
    ASSERT_NE(nullptr, exportButton);
    ASSERT_NE(nullptr, cancelButton);
    ASSERT_NE(nullptr, statusLabel);
    ASSERT_NE(nullptr, outputTable);
    outputPathEdit->setText(outputPath);

    exportButton->click();
    ASSERT_TRUE(waitForCondition([&] { return pipelineProbe->started().available() > 0; }));
    ASSERT_TRUE(pipelineProbe->started().tryAcquire());
    EXPECT_FALSE(exportButton->isEnabled());
    EXPECT_TRUE(cancelButton->isEnabled());

    cancelButton->click();

    ASSERT_TRUE(waitForCondition(
        [&] { return statusLabel->text().contains(QStringLiteral("cancelled"), Qt::CaseInsensitive); }));
    EXPECT_TRUE(statusLabel->text().contains(QStringLiteral("cancelled"), Qt::CaseInsensitive));
    EXPECT_TRUE(outputTable->item(0, 2)->text().contains(QStringLiteral("cancelled"), Qt::CaseInsensitive));
    EXPECT_TRUE(exportButton->isEnabled());
    EXPECT_EQ(QStringLiteral("Close"), cancelButton->text());
}

TEST(ExportDialogTest, SubmitsRemoteRequestAndRestoresDesktopOutputPath)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const QString sourcePath = QDir(directory.path()).filePath(QStringLiteral("current.arw"));
    const QString outputPath = QDir(directory.path()).filePath(QStringLiteral("remote-output.jpg"));
    QFile sourceFile(sourcePath);
    ASSERT_TRUE(sourceFile.open(QIODevice::WriteOnly));
    ASSERT_EQ(1, sourceFile.write("x"));
    sourceFile.close();
    const QUuid storageId = QUuid::createUuid();
    ASSERT_TRUE(writeStorageMarker(directory.path(), storageId));
    QSettings settings(QDir(directory.path()).filePath(QStringLiteral("settings.ini")), QSettings::IniFormat);
    auto remoteExecutor = std::make_unique<RecordingRemoteExecutor>();
    RecordingRemoteExecutor* const remoteProbe = remoteExecutor.get();
    auto remoteAdapter = std::make_unique<worker::client::RemoteExportExecutionAdapter>(std::move(remoteExecutor));
    core::orchestration::ExportSchedulingConfiguration configuration;
    configuration.localSlotLimit = 1;
    configuration.remoteSlotLimit = 1;
    configuration.enforceLocalResourceReserve = false;
    core::orchestration::ExportOrchestrator orchestrator(
        std::make_unique<RecordingExportPipeline>(), std::move(remoteAdapter), nullptr, configuration);
    const core::orchestration::EditorState editorState = makeEditorState(sourcePath);
    settings::QtWorkerProfileSettingsAdapter workerProfiles(settings);
    const core::client::WorkerProfileListResult initialProfiles = workerProfiles.listWorkerProfiles();
    ASSERT_TRUE(initialProfiles.hasValue());
    ASSERT_EQ(1U, initialProfiles.value().size());
    const core::client::WorkerProfileSnapshot& initialProfile = initialProfiles.value().front();
    const core::client::WorkerProfileResult updatedProfile =
        workerProfiles.updateWorkerProfile(core::client::UpdateWorkerProfileCommand{
            initialProfile.id, initialProfile.displayName, "192.168.0.42", 49200, true, {}, {}});
    ASSERT_TRUE(updatedProfile.hasValue());
    settings::QtExportSettingsAdapter exportDefaults(settings);
    QtExportClientAdapter exportAdapter(orchestrator, workerProfiles);
    ExportDialog dialog(exportAdapter, exportAdapter, editorState, workerProfiles, exportDefaults);

    QLineEdit* outputPathEdit = dialog.findChild<QLineEdit*>(QStringLiteral("exportOutputPathEdit"));
    QComboBox* executionCombo = dialog.findChild<QComboBox*>(QStringLiteral("exportExecutionCombo"));
    QComboBox* profileCombo = dialog.findChild<QComboBox*>(QStringLiteral("exportWorkerProfileCombo"));
    QPushButton* exportButton = dialog.findChild<QPushButton*>(QStringLiteral("exportStartButton"));
    QLabel* statusLabel = dialog.findChild<QLabel*>(QStringLiteral("exportStatusLabel"));
    ASSERT_NE(nullptr, outputPathEdit);
    ASSERT_NE(nullptr, executionCombo);
    ASSERT_NE(nullptr, profileCombo);
    EXPECT_EQ(nullptr, dialog.findChild<QLineEdit*>(QStringLiteral("exportExpectedSourceStorageIdEdit")));
    EXPECT_EQ(nullptr, dialog.findChild<QLineEdit*>(QStringLiteral("exportExpectedOutputStorageIdEdit")));
    ASSERT_NE(nullptr, exportButton);
    ASSERT_NE(nullptr, statusLabel);

    outputPathEdit->setText(outputPath);
    executionCombo->setCurrentIndex(
        executionCombo->findData(static_cast<int>(core::client::ExportPlacementPolicy::RemoteOnly)));
    profileCombo->setCurrentIndex(profileCombo->findData(QString::fromStdString(updatedProfile.value().id.value)));
    QEventLoop eventLoop;
    QTimer::singleShot(5000, &eventLoop, &QEventLoop::quit);
    QObject::connect(
        &orchestrator, &core::orchestration::ExportOrchestrator::exportCompleted, &eventLoop, &QEventLoop::quit);

    exportButton->click();
    eventLoop.exec();
    ASSERT_TRUE(waitForCondition(
        [&] { return statusLabel->text().contains(QStringLiteral("completed"), Qt::CaseInsensitive); }));

    const std::optional<worker::client::RemoteRenderEndpoint> endpoint = remoteProbe->endpoint();
    const std::optional<worker::client::RemoteRenderRequest> request = remoteProbe->request();
    ASSERT_TRUE(endpoint.has_value());
    ASSERT_TRUE(request.has_value());
    EXPECT_EQ(QStringLiteral("192.168.0.42"), endpoint->host);
    EXPECT_EQ(49200, endpoint->port);
    EXPECT_EQ(QStringLiteral("current.arw"), request->sourceRelativePath);
    EXPECT_EQ(QStringLiteral("remote-output.jpg"), request->outputRelativePath);
    EXPECT_EQ(editorState.params, request->developParams);
    EXPECT_TRUE(statusLabel->text().contains(QFileInfo(outputPath).absoluteFilePath()));
    EXPECT_TRUE(statusLabel->text().contains(QStringLiteral("completed"), Qt::CaseInsensitive));
    EXPECT_FALSE(exportButton->isEnabled());

    const core::client::ExportDefaultsResult restored = exportDefaults.exportDefaults();
    ASSERT_TRUE(restored.hasValue());
    EXPECT_EQ(core::client::ExportPlacementPolicy::RemoteOnly, restored.value().execution.placementPolicy);
    ASSERT_TRUE(restored.value().execution.preferredWorkerProfileId.has_value());
    EXPECT_EQ(updatedProfile.value().id, *restored.value().execution.preferredWorkerProfileId);
    const core::client::WorkerProfileListResult restoredProfiles = workerProfiles.listWorkerProfiles();
    ASSERT_TRUE(restoredProfiles.hasValue());
    ASSERT_EQ(1U, restoredProfiles.value().size());
    EXPECT_EQ(storageId.toString(QUuid::WithoutBraces).toStdString(),
              restoredProfiles.value().front().expectedSourceStorageId);
    EXPECT_EQ(storageId.toString(QUuid::WithoutBraces).toStdString(),
              restoredProfiles.value().front().expectedOutputStorageId);
}

TEST(ExportDialogTest, AutoWithDisabledProfileFallsBackToLocalInsteadOfBlockingInUi)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const QString sourcePath = QDir(directory.path()).filePath(QStringLiteral("current.arw"));
    const QString outputPath = QDir(directory.path()).filePath(QStringLiteral("auto-output.jpg"));
    QSettings settings(QDir(directory.path()).filePath(QStringLiteral("settings.ini")), QSettings::IniFormat);
    auto pipeline = std::make_unique<RecordingExportPipeline>();
    RecordingExportPipeline* const localProbe = pipeline.get();
    auto remoteExecutor = std::make_unique<RecordingRemoteExecutor>();
    RecordingRemoteExecutor* const remoteProbe = remoteExecutor.get();
    auto remoteAdapter = std::make_unique<worker::client::RemoteExportExecutionAdapter>(std::move(remoteExecutor));
    core::orchestration::ExportSchedulingConfiguration configuration;
    configuration.localSlotLimit = 1;
    configuration.remoteSlotLimit = 1;
    configuration.enforceLocalResourceReserve = false;
    core::orchestration::ExportOrchestrator orchestrator(
        std::move(pipeline), std::move(remoteAdapter), nullptr, configuration);
    settings::QtWorkerProfileSettingsAdapter workerProfiles(settings);
    const core::client::WorkerProfileListResult initialProfiles = workerProfiles.listWorkerProfiles();
    ASSERT_TRUE(initialProfiles.hasValue());
    ASSERT_EQ(1U, initialProfiles.value().size());
    ASSERT_TRUE(workerProfiles
                    .setWorkerProfileEnabled(
                        core::client::SetWorkerProfileEnabledCommand{initialProfiles.value().front().id, false})
                    .hasValue());
    settings::QtExportSettingsAdapter exportDefaults(settings);
    QtExportClientAdapter exportAdapter(orchestrator, workerProfiles);
    ExportDialog dialog(exportAdapter, exportAdapter, makeEditorState(sourcePath), workerProfiles, exportDefaults);

    QLineEdit* outputPathEdit = dialog.findChild<QLineEdit*>(QStringLiteral("exportOutputPathEdit"));
    QComboBox* executionCombo = dialog.findChild<QComboBox*>(QStringLiteral("exportExecutionCombo"));
    QPushButton* exportButton = dialog.findChild<QPushButton*>(QStringLiteral("exportStartButton"));
    QLabel* statusLabel = dialog.findChild<QLabel*>(QStringLiteral("exportStatusLabel"));
    ASSERT_NE(nullptr, outputPathEdit);
    ASSERT_NE(nullptr, executionCombo);
    ASSERT_NE(nullptr, exportButton);
    ASSERT_NE(nullptr, statusLabel);

    outputPathEdit->setText(outputPath);
    executionCombo->setCurrentIndex(
        executionCombo->findData(static_cast<int>(core::client::ExportPlacementPolicy::Auto)));
    QEventLoop eventLoop;
    QTimer::singleShot(5000, &eventLoop, &QEventLoop::quit);
    QObject::connect(
        &orchestrator, &core::orchestration::ExportOrchestrator::exportCompleted, &eventLoop, &QEventLoop::quit);

    exportButton->click();
    eventLoop.exec();
    ASSERT_TRUE(waitForCondition(
        [&] { return statusLabel->text().contains(QStringLiteral("completed"), Qt::CaseInsensitive); }));

    ASSERT_TRUE(localProbe->request().has_value());
    EXPECT_FALSE(remoteProbe->request().has_value());
    EXPECT_TRUE(statusLabel->text().contains(QStringLiteral("completed"), Qt::CaseInsensitive));
    const core::client::ExportDefaultsResult restored = exportDefaults.exportDefaults();
    ASSERT_TRUE(restored.hasValue());
    EXPECT_EQ(core::client::ExportPlacementPolicy::Auto, restored.value().execution.placementPolicy);
}

}  // namespace
}  // namespace flexraw::ui::export_
