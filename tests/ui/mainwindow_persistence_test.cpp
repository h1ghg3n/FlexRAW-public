#include <functional>
#include <memory>
#include <stdexcept>
#include <vector>

#include <QAction>
#include <QApplication>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QSettings>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>

#include <gtest/gtest.h>

#include "catalog_database.h"
#include "catalog_editor_facade.h"
#include "catalog_list_widget.h"
#include "catalog_orchestrator.h"
#include "catalog_photo_repository.h"
#include "catalog_session_orchestrator.h"
#include "catalog_thumbnail_orchestrator.h"
#include "catalog_thumbnail_pipeline.h"
#include "editor_client_projection.h"
#include "editor_orchestrator.h"
#include "export_orchestrator.h"
#include "export_pipeline.h"
#include "mainwindow.h"
#include "performance_settings_page.h"
#include "preset_orchestrator.h"
#include "preview_orchestrator.h"
#include "preview_pipeline.h"
#include "qt_export_client_adapter.h"
#include "qt_export_settings_adapter.h"
#include "qt_source_resolution_event_source.h"
#include "qt_worker_profile_settings_adapter.h"
#include "settings_dialog.h"
#include "source_fingerprint.h"
#include "test_path_identity_service.h"

namespace flexraw::ui::mainwindow
{
namespace
{

class DormantPersistencePreviewPipeline final : public core::orchestration::IPreviewPipeline
{
public:
    // 목적: persistence GUI test에서 실제 Preview processing 생략
    // 입력: request/tier/cancellationToken: interface 일치를 위한 미사용 context
    // 출력: test 전용 Cancelled 오류
    [[nodiscard]] core::orchestration::PreviewPipelineResult render(const core::orchestration::PreviewRequest&,
                                                                    core::orchestration::PreviewTier,
                                                                    const core::types::CancellationToken&) override
    {
        return core::orchestration::PreviewPipelineResult::failure(
            {core::types::ErrorCode::Cancelled, QStringLiteral("Persistence test does not render previews.")});
    }
};

// 목적: persistence GUI test용 실제 raster source와 Catalog entry 이름 생성
// 입력: folderPath: test source folder, index: stable row 순서
// 출력: Ready 상태의 raster Catalog entry
[[nodiscard]] core::catalog::CatalogEntry makePersistenceEntry(const QString& folderPath, int index)
{
    const QString displayName = QStringLiteral("persistence-%1.jpg").arg(index);
    return {
        core::types::FileDescriptor{
            QDir(folderPath).filePath(displayName),
            QStringLiteral("jpg"),
            displayName,
            core::types::SupportedFileKind::RasterImage,
        },
        core::types::FileScanStatus::Ready,
    };
}

// 목적: queued Qt event와 autosave timer가 기대 상태를 만들 때까지 bounded 대기
// 입력: predicate: 완료 조건, timeoutMs: 최대 대기 시간
// 출력: 제한 시간 안에 조건을 만족하면 true
[[nodiscard]] bool waitForPersistenceCondition(const std::function<bool()>& predicate, int timeoutMs = 2000)
{
    QElapsedTimer timer;
    timer.start();
    while (!predicate() && timer.elapsed() < timeoutMs)
    {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        QThread::msleep(1);
    }
    return predicate();
}

class MainWindowPersistenceContext final
{
public:
    // 목적: 실제 Catalog와 AutoSave Editor를 사용하는 MainWindow persistence fixture 조립
    // 입력: 없음
    // 출력: 두 Photo와 GUI/composition dependency를 소유한 test context
    explicit MainWindowPersistenceContext(core::client::IRuntimeResourceSettingsClient* resources = nullptr)
    {
        if (!directory.isValid())
        {
            throw std::runtime_error("Unable to create persistence test directory.");
        }
        catalogPath = QDir(directory.path()).filePath(QStringLiteral("persistence.flexraw-catalog"));
        photoFolder = QDir(directory.path()).filePath(QStringLiteral("photos"));
        if (!QDir().mkpath(photoFolder))
        {
            throw std::runtime_error("Unable to create persistence photo directory.");
        }

        QImage source(2, 2, QImage::Format_RGB32);
        source.fill(Qt::white);
        QVector<core::catalog::CatalogEntry> entries;
        for (int index = 0; index < 2; ++index)
        {
            const core::catalog::CatalogEntry entry = makePersistenceEntry(photoFolder, index);
            if (!source.save(entry.file.path))
            {
                throw std::runtime_error("Unable to save persistence source.");
            }
            entries.push_back(entry);
        }

        {
            core::catalog::CatalogDatabaseOpenResult database = core::catalog::CatalogDatabase::open(catalogPath);
            if (database.hasError())
            {
                throw std::runtime_error("Unable to open persistence test catalog.");
            }
            core::catalog::CatalogPhotoRepository repository(*database.value());
            if (repository.upsert(entries).hasError())
            {
                throw std::runtime_error("Unable to seed persistence test catalog.");
            }
            core::types::CancellationSource cancellation;
            for (const core::catalog::CatalogEntry& entry : entries)
            {
                const core::catalog::CatalogPhotoRecordResult record = repository.findBySourcePath(entry.file.path);
                if (record.hasError() || !record.value().has_value())
                {
                    throw std::runtime_error("Unable to resolve persistence test photo.");
                }
                const core::catalog::SourceFingerprintResult fingerprint = core::catalog::calculateSourceFingerprint(
                    core::types::SourceLocator{entry.file.path}, cancellation.token());
                if (fingerprint.hasError() ||
                    repository.establishSourceFingerprint(record.value()->id, fingerprint.value()).hasError())
                {
                    throw std::runtime_error("Unable to establish persistence test source identity.");
                }
                photoIds.push_back(record.value()->id);
            }
        }

        previewOrchestrator = std::make_unique<core::orchestration::PreviewOrchestrator>(
            std::make_unique<DormantPersistencePreviewPipeline>());
        catalogOrchestrator = std::make_unique<core::orchestration::CatalogOrchestrator>();
        if (catalogOrchestrator->openCatalog(catalogPath).hasError())
        {
            throw std::runtime_error("Unable to activate persistence test catalog.");
        }
        catalogThumbnailOrchestrator = std::make_unique<core::orchestration::CatalogThumbnailOrchestrator>(
            std::make_unique<core::orchestration::FileCatalogThumbnailPipeline>());
        editorOrchestrator = std::make_unique<core::orchestration::EditorOrchestrator>(
            *previewOrchestrator, *catalogOrchestrator, core::client::EditorPersistenceMode::AutoSave);
        presetOrchestrator =
            std::make_unique<core::orchestration::PresetOrchestrator>(*catalogOrchestrator, *editorOrchestrator);
        catalogSessionOrchestrator = std::make_unique<core::orchestration::CatalogSessionOrchestrator>(
            *catalogOrchestrator, *editorOrchestrator);
        sourceResolutionEventSource =
            std::make_unique<core::orchestration::QtSourceResolutionEventSource>(*catalogOrchestrator);
        catalogEditorFacade = std::make_unique<facade::CatalogEditorFacade>(*catalogOrchestrator,
                                                                            *catalogSessionOrchestrator,
                                                                            *catalogThumbnailOrchestrator,
                                                                            *editorOrchestrator,
                                                                            *sourceResolutionEventSource);
        exportOrchestrator = std::make_unique<core::orchestration::ExportOrchestrator>(
            std::make_unique<core::orchestration::FileExportPipeline>(::flexraw::test::testPathIdentityService()));
        applicationSettings = std::make_unique<QSettings>(
            QDir(directory.path()).filePath(QStringLiteral("settings.ini")), QSettings::IniFormat);
        workerProfiles = std::make_unique<settings::QtWorkerProfileSettingsAdapter>(*applicationSettings);
        exportDefaults = std::make_unique<settings::QtExportSettingsAdapter>(*applicationSettings);
        exportAdapter = std::make_unique<export_::QtExportClientAdapter>(*exportOrchestrator, *workerProfiles);
        window = std::make_unique<MainWindow>(*catalogEditorFacade,
                                              *presetOrchestrator,
                                              *exportAdapter,
                                              *exportAdapter,
                                              *exportDefaults,
                                              *applicationSettings,
                                              *workerProfiles,
                                              CatalogStartupNotice{},
                                              nullptr,
                                              nullptr,
                                              nullptr,
                                              nullptr,
                                              facade::DisplayTargetResolver{},
                                              nullptr,
                                              nullptr,
                                              nullptr,
                                              nullptr,
                                              resources);
    }

    QTemporaryDir directory;
    QString catalogPath;
    QString photoFolder;
    std::vector<core::types::PhotoId> photoIds;
    std::unique_ptr<core::orchestration::PreviewOrchestrator> previewOrchestrator;
    std::unique_ptr<core::orchestration::CatalogOrchestrator> catalogOrchestrator;
    std::unique_ptr<core::orchestration::CatalogThumbnailOrchestrator> catalogThumbnailOrchestrator;
    std::unique_ptr<core::orchestration::EditorOrchestrator> editorOrchestrator;
    std::unique_ptr<core::orchestration::PresetOrchestrator> presetOrchestrator;
    std::unique_ptr<core::orchestration::CatalogSessionOrchestrator> catalogSessionOrchestrator;
    std::unique_ptr<core::orchestration::QtSourceResolutionEventSource> sourceResolutionEventSource;
    std::unique_ptr<facade::CatalogEditorFacade> catalogEditorFacade;
    std::unique_ptr<core::orchestration::ExportOrchestrator> exportOrchestrator;
    std::unique_ptr<QSettings> applicationSettings;
    std::unique_ptr<settings::QtWorkerProfileSettingsAdapter> workerProfiles;
    std::unique_ptr<settings::QtExportSettingsAdapter> exportDefaults;
    std::unique_ptr<export_::QtExportClientAdapter> exportAdapter;
    std::unique_ptr<MainWindow> window;
};

class MainWindowResourceSettingsProbe final : public core::client::IRuntimeResourceSettingsClient
{
public:
    // 목적: MainWindow의 borrowed client 전달을 실제 modal consumer에서 관찰
    // 입력: 없음
    // 출력: consumer 미연결 snapshot
    core::client::RuntimeResourceSettingsResult resourceSettings() override
    {
        ++loads;
        return core::client::RuntimeResourceSettingsResult::success({});
    }
    // 목적: Cancel에서 잘못된 resource 저장을 검출
    // 입력: choice: 미사용
    // 출력: test 전용 오류
    core::client::RuntimeResourceSettingsResult saveResourceSettings(
        const core::client::RuntimeResourceSettingsChoice&) override
    {
        ++writes;
        return core::client::RuntimeResourceSettingsResult::failure(
            {core::client::ResourceSettingsErrorCode::WriteFailed, "private probe"});
    }
    int loads{0}, writes{0};
};

TEST(MainWindowPersistenceTest, SettingsActionBorrowsOptionalRuntimeClientWithoutSavingOnCancel)
{
    for (const bool provided : {false, true})
    {
        MainWindowResourceSettingsProbe resources;
        MainWindowPersistenceContext context(provided ? &resources : nullptr);
        auto* action = context.window->findChild<QAction*>(QStringLiteral("settingsAction"));
        ASSERT_NE(nullptr, action);
        QTimer::singleShot(0, context.window.get(), [&] {
            auto* dialog = qobject_cast<settings::SettingsDialog*>(QApplication::activeModalWidget());
            ASSERT_NE(nullptr, dialog);
            EXPECT_EQ(provided, dialog->findChild<settings::PerformanceSettingsPage*>() != nullptr);
            RecordProperty("devicePixelRatio", dialog->devicePixelRatioF());
            dialog->reject();
        });
        action->trigger();
        EXPECT_EQ(provided ? 1 : 0, resources.loads);
        EXPECT_EQ(0, resources.writes);
    }
}

TEST(MainWindowPersistenceTest, DisplaysRuntimeStateAndRetriesFailedAutoSaveExplicitly)
{
    MainWindowPersistenceContext context;
    auto* catalogList = context.window->findChild<catalog::CatalogListWidget*>();
    QLabel* persistenceLabel = context.window->findChild<QLabel*>(QStringLiteral("developPersistenceStatusLabel"));
    QAction* saveAction = context.window->findChild<QAction*>(QStringLiteral("saveDevelopAction"));
    ASSERT_NE(nullptr, catalogList);
    ASSERT_NE(nullptr, persistenceLabel);
    ASSERT_NE(nullptr, saveAction);
    ASSERT_EQ(2, catalogList->count());

    catalogList->setCurrentRow(0);
    ASSERT_TRUE(waitForPersistenceCondition([&] {
        return context.catalogEditorFacade->editorSnapshot().photoId.value == context.photoIds[0].value &&
               persistenceLabel->text() == QStringLiteral("All changes saved.");
    }));

    core::client::EditorDevelopParams params = context.catalogEditorFacade->editorSnapshot().params;
    params.exposureEv = 0.5F;
    ASSERT_TRUE(context.catalogEditorFacade->updateDevelopParams({params}).hasValue());
    ASSERT_TRUE(waitForPersistenceCondition([&] {
        return context.catalogEditorFacade->editorSnapshot().persistenceState ==
                   core::client::EditorPersistenceState::Pending &&
               persistenceLabel->text() == QStringLiteral("Saving changes...");
    }));

    (void)context.catalogOrchestrator->closeCatalog();
    ASSERT_TRUE(waitForPersistenceCondition([&] {
        const core::client::EditorSnapshot snapshot = context.catalogEditorFacade->editorSnapshot();
        return snapshot.persistenceState == core::client::EditorPersistenceState::Failed &&
               persistenceLabel->text() ==
                   QStringLiteral("Save conflict detected. Review the photo and press Ctrl+S to retry.") &&
               saveAction->isEnabled();
    }));
    ASSERT_TRUE(context.catalogEditorFacade->editorSnapshot().persistenceError.has_value());
    EXPECT_EQ(core::client::ClientErrorCode::Conflict,
              context.catalogEditorFacade->editorSnapshot().persistenceError->code);

    ASSERT_TRUE(context.catalogOrchestrator->openCatalog(context.catalogPath).hasValue());
    saveAction->trigger();
    ASSERT_TRUE(waitForPersistenceCondition([&] {
        const core::client::EditorSnapshot snapshot = context.catalogEditorFacade->editorSnapshot();
        return snapshot.persistenceState == core::client::EditorPersistenceState::Clean && !snapshot.dirty &&
               persistenceLabel->text() == QStringLiteral("All changes saved.");
    }));
}

TEST(MainWindowPersistenceTest, SavesAndAppliesCatalogPresetThroughRuntimeContract)
{
    MainWindowPersistenceContext context;
    auto* catalogList = context.window->findChild<catalog::CatalogListWidget*>();
    auto* presetList = context.window->findChild<QListWidget*>(QStringLiteral("presetList"));
    auto* name = context.window->findChild<QLineEdit*>(QStringLiteral("presetNameEdit"));
    auto* category = context.window->findChild<QLineEdit*>(QStringLiteral("presetCategoryEdit"));
    auto* save = context.window->findChild<QPushButton*>(QStringLiteral("saveCurrentPresetButton"));
    auto* apply = context.window->findChild<QPushButton*>(QStringLiteral("applyPresetButton"));
    ASSERT_NE(nullptr, catalogList);
    ASSERT_NE(nullptr, presetList);
    ASSERT_NE(nullptr, name);
    ASSERT_NE(nullptr, category);
    ASSERT_NE(nullptr, save);
    ASSERT_NE(nullptr, apply);

    catalogList->setCurrentRow(0);
    ASSERT_TRUE(waitForPersistenceCondition([&] {
        return context.catalogEditorFacade->editorSnapshot().photoId.value == context.photoIds[0].value &&
               name->isEnabled();
    }));

    core::client::EditorDevelopParams params = context.catalogEditorFacade->editorSnapshot().params;
    params.exposureEv = 0.75F;
    ASSERT_TRUE(context.catalogEditorFacade->updateDevelopParams({params}).hasValue());
    name->setText(QStringLiteral("Evening"));
    category->setText(QStringLiteral("Film"));
    ASSERT_TRUE(save->isEnabled());
    save->click();
    ASSERT_TRUE(waitForPersistenceCondition([&] { return presetList->count() == 1; }));
    EXPECT_EQ(QStringLiteral("Film / Evening"), presetList->item(0)->text());
    EXPECT_TRUE(name->text().isEmpty());

    params = context.catalogEditorFacade->editorSnapshot().params;
    params.exposureEv = -1.0F;
    ASSERT_TRUE(context.catalogEditorFacade->updateDevelopParams({params}).hasValue());
    ASSERT_TRUE(apply->isEnabled());
    apply->click();
    ASSERT_TRUE(waitForPersistenceCondition(
        [&] { return context.catalogEditorFacade->editorSnapshot().params.exposureEv == 0.75F; }));

    const core::client::EditorResult undone = context.catalogEditorFacade->undoDevelop();
    ASSERT_TRUE(undone.hasValue());
    EXPECT_FLOAT_EQ(-1.0F, undone.value().params.exposureEv);
}

TEST(MainWindowPersistenceTest, PreservesSelectionAndPageWhenRuntimeFlushFails)
{
    MainWindowPersistenceContext context;
    auto* catalogList = context.window->findChild<catalog::CatalogListWidget*>();
    QLabel* persistenceLabel = context.window->findChild<QLabel*>(QStringLiteral("developPersistenceStatusLabel"));
    QAction* saveAction = context.window->findChild<QAction*>(QStringLiteral("saveDevelopAction"));
    ASSERT_NE(nullptr, catalogList);
    ASSERT_NE(nullptr, persistenceLabel);
    ASSERT_NE(nullptr, saveAction);

    catalogList->setCurrentRow(0);
    ASSERT_TRUE(waitForPersistenceCondition(
        [&] { return context.catalogEditorFacade->editorSnapshot().photoId.value == context.photoIds[0].value; }));
    const core::client::EditorSnapshot selected = context.catalogEditorFacade->editorSnapshot();
    core::client::EditorDevelopParams local = selected.params;
    local.exposureEv = 0.75F;
    ASSERT_TRUE(context.catalogEditorFacade->updateDevelopParams({local}).hasValue());

    core::types::DevelopParams external = core::orchestration::fromClientDevelopParams(selected.params);
    external.exposureEv = -0.75F;
    ASSERT_TRUE(
        context.catalogOrchestrator
            ->saveDevelopState(core::types::PhotoId{selected.photoId.value}, external, selected.persistedRevision.value)
            .hasValue());

    catalogList->setCurrentRow(1);
    ASSERT_TRUE(waitForPersistenceCondition([&] {
        const core::client::EditorSnapshot snapshot = context.catalogEditorFacade->editorSnapshot();
        return snapshot.persistenceState == core::client::EditorPersistenceState::Failed && snapshot.hasSelection &&
               persistenceLabel->text() ==
                   QStringLiteral("Save conflict detected. Review the photo and press Ctrl+S to retry.") &&
               saveAction->isEnabled();
    }));
    const core::client::EditorSnapshot afterNavigation = context.catalogEditorFacade->editorSnapshot();
    EXPECT_EQ(context.photoIds[0].value, afterNavigation.photoId.value);
    EXPECT_TRUE(afterNavigation.dirty);
    ASSERT_TRUE(afterNavigation.persistenceError.has_value());
    EXPECT_EQ(core::client::ClientErrorCode::Conflict, afterNavigation.persistenceError->code);
    EXPECT_EQ(0, catalogList->currentRow());
}

}  // namespace
}  // namespace flexraw::ui::mainwindow
