#include <functional>
#include <memory>
#include <stdexcept>
#include <utility>
#include <vector>

#include <QAction>
#include <QApplication>
#include <QCloseEvent>
#include <QColor>
#include <QColorSpace>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMouseEvent>
#include <QPushButton>
#include <QSettings>
#include <QShowEvent>
#include <QSlider>
#include <QTemporaryDir>
#include <QThread>

#include <gtest/gtest.h>

#include "catalog_database.h"
#include "catalog_editor_facade.h"
#include "catalog_list_widget.h"
#include "catalog_orchestrator.h"
#include "catalog_photo_repository.h"
#include "catalog_session_orchestrator.h"
#include "catalog_thumbnail_orchestrator.h"
#include "catalog_thumbnail_pipeline.h"
#include "compute_permit_pool.h"
#include "editor_client_projection.h"
#include "editor_orchestrator.h"
#include "export_orchestrator.h"
#include "export_pipeline.h"
#include "local_mask_controller.h"
#include "local_mask_overlay.h"
#include "local_mask_panel.h"
#include "mainwindow.h"
#include "preset_orchestrator.h"
#include "preview_orchestrator.h"
#include "preview_pipeline.h"
#include "preview_widget.h"
#include "qt_export_client_adapter.h"
#include "qt_export_settings_adapter.h"
#include "qt_source_resolution_event_source.h"
#include "qt_worker_profile_settings_adapter.h"
#include "source_fingerprint.h"
#include "test_path_identity_service.h"

namespace flexraw::ui::mainwindow
{
namespace
{
namespace c = core::client;

// 목적: mask-integration GUI test용 실제 raster source와 Catalog entry 이름 생성
// 입력: folderPath: test source folder, index: stable row 순서
// 출력: Ready 상태의 raster Catalog entry
[[nodiscard]] core::catalog::CatalogEntry makeMaskIntegrationEntry(const QString& folderPath, int index)
{
    const QString displayName = QStringLiteral("mask-integration-%1.png").arg(index);
    return {
        core::types::FileDescriptor{
            QDir(folderPath).filePath(displayName),
            QStringLiteral("png"),
            displayName,
            core::types::SupportedFileKind::RasterImage,
        },
        core::types::FileScanStatus::Ready,
    };
}

// 목적: queued Qt event와 autosave timer가 기대 상태를 만들 때까지 bounded 대기
// 입력: predicate: 완료 조건, timeoutMs: 최대 대기 시간
// 출력: 제한 시간 안에 조건을 만족하면 true
[[nodiscard]] bool waitForMaskIntegrationCondition(const std::function<bool()>& predicate, int timeoutMs = 2000)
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

class MainWindowMaskIntegrationContext final
{
public:
    // 목적: 실제 Catalog와 AutoSave Editor를 사용하는 MainWindow mask-integration fixture 조립
    // 입력: 없음
    // 출력: 두 Photo와 GUI/composition dependency를 소유한 test context
    explicit MainWindowMaskIntegrationContext(bool capability = true,
                                              platform::IDisplayProfileService* displayProfiles = nullptr,
                                              facade::DisplayTargetResolver displayResolver = {})
    {
        if (!directory.isValid())
        {
            throw std::runtime_error("Unable to create mask-integration test directory.");
        }
        catalogPath = QDir(directory.path()).filePath(QStringLiteral("mask-integration.flexraw-catalog"));
        photoFolder = QDir(directory.path()).filePath(QStringLiteral("photos"));
        if (!QDir().mkpath(photoFolder))
        {
            throw std::runtime_error("Unable to create mask-integration photo directory.");
        }

        QImage source(101, 73, QImage::Format_RGB32);
        source.fill(QColor(80, 90, 100));
        QVector<core::catalog::CatalogEntry> entries;
        for (int index = 0; index < 2; ++index)
        {
            const core::catalog::CatalogEntry entry = makeMaskIntegrationEntry(photoFolder, index);
            if (!source.save(entry.file.path))
            {
                throw std::runtime_error("Unable to save mask-integration source.");
            }
            entries.push_back(entry);
        }

        {
            core::catalog::CatalogDatabaseOpenResult database = core::catalog::CatalogDatabase::open(catalogPath);
            if (database.hasError())
            {
                throw std::runtime_error("Unable to open mask-integration test catalog.");
            }
            core::catalog::CatalogPhotoRepository repository(*database.value());
            if (repository.upsert(entries).hasError())
            {
                throw std::runtime_error("Unable to seed mask-integration test catalog.");
            }
            core::types::CancellationSource cancellation;
            for (const core::catalog::CatalogEntry& entry : entries)
            {
                const core::catalog::CatalogPhotoRecordResult record = repository.findBySourcePath(entry.file.path);
                if (record.hasError() || !record.value().has_value())
                {
                    throw std::runtime_error("Unable to resolve mask-integration test photo.");
                }
                const core::catalog::SourceFingerprintResult fingerprint = core::catalog::calculateSourceFingerprint(
                    core::types::SourceLocator{entry.file.path}, cancellation.token());
                if (fingerprint.hasError() ||
                    repository.establishSourceFingerprint(record.value()->id, fingerprint.value()).hasError())
                {
                    throw std::runtime_error("Unable to establish mask-integration test source identity.");
                }
                photoIds.push_back(record.value()->id);
            }
        }

        previewOrchestrator = std::make_unique<core::orchestration::PreviewOrchestrator>(
            std::make_unique<core::orchestration::FilePreviewPipeline>(
                QDir(directory.path()).filePath(QStringLiteral("preview-cache")), permits));
        catalogOrchestrator = std::make_unique<core::orchestration::CatalogOrchestrator>();
        if (catalogOrchestrator->openCatalog(catalogPath).hasError())
        {
            throw std::runtime_error("Unable to activate mask-integration test catalog.");
        }
        catalogThumbnailOrchestrator = std::make_unique<core::orchestration::CatalogThumbnailOrchestrator>(
            std::make_unique<core::orchestration::FileCatalogThumbnailPipeline>());
        editorOrchestrator = std::make_unique<core::orchestration::EditorOrchestrator>(
            *previewOrchestrator, *catalogOrchestrator, core::client::EditorPersistenceMode::AutoSave, nullptr, true);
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
        const auto subscription = catalogEditorFacade->subscribeToPreviewPresentation(
            [this](const c::PreviewPresentationEvent& event) { presentation = event.snapshot; });
        if (subscription.hasError())
            throw std::runtime_error("Unable to subscribe to actual Preview events.");
        previewSubscription = subscription.value();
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
                                              displayProfiles,
                                              std::move(displayResolver),
                                              nullptr,
                                              nullptr,
                                              capability ? editorOrchestrator.get() : nullptr,
                                              capability ? editorOrchestrator.get() : nullptr);
    }

    core::orchestration::ComputePermitPool permits{1};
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
    c::PreviewPresentationSnapshot presentation;
    c::PreviewPresentationSubscriptionHandle previewSubscription;
};

class MainWindowLocalMaskTest : public testing::Test
{
protected:
    // 목적: 실제 window 선택과 verified Normal 준비
    // 입력: 없음
    // 출력: current photo와 공개 Mask controller 확보
    void SetUp() override
    {
        context = std::make_unique<MainWindowMaskIntegrationContext>();
        context->window->resize(1100, 780);
        context->window->show();
        list = context->window->findChild<catalog::CatalogListWidget*>();
        controller = context->window->findChild<editor::LocalMaskController*>(QStringLiteral("localMaskController"));
        ASSERT_NE(nullptr, list);
        ASSERT_NE(nullptr, controller);
        list->setCurrentRow(0);
        ASSERT_TRUE(waitForMaskIntegrationCondition(
            [&] {
                return context->editorOrchestrator->editorSnapshot().photoId.value == context->photoIds[0].value &&
                       context->presentation.currentFrame.has_value();
            },
            5000));
    }
    // 목적: 공개 action 이름으로 실제 Qt action 조회
    // 입력: name: action objectName
    // 출력: window-owned action
    QAction* action(const char* name)
    {
        auto* result = context->window->findChild<QAction*>(QString::fromLatin1(name));
        EXPECT_NE(nullptr, result);
        return result;
    }
    // 목적: 공개 panel button click
    // 입력: name: localMask suffix
    // 출력: 사용자 command 경로
    void click(const char* name)
    {
        auto* result =
            context->window->findChild<QPushButton*>(QStringLiteral("localMask") + QString::fromLatin1(name));
        ASSERT_NE(nullptr, result);
        result->click();
    }
    // 목적: Tool 준비 후 새 linear draft 시작
    // 입력: 없음
    // 출력: Runtime-issued own draft
    void draft()
    {
        action("localMaskAction")->trigger();
        ASSERT_TRUE(waitForMaskIntegrationCondition([&] { return controller->readiness().mutationReady; }, 5000));
        click("Linear");
        ASSERT_TRUE(waitForMaskIntegrationCondition([&] { return controller->readiness().ownDraft; }));
    }
    // 목적: 아직 editingFinished되지 않은 EV text 설정
    // 입력: text: 사용자 입력
    // 출력: Apply 또는 host transition이 flush해야 할 text
    void exposure(const char* text)
    {
        context->window->findChild<QLineEdit*>(QStringLiteral("localMaskExposure"))->setText(QString::fromLatin1(text));
    }
    std::unique_ptr<MainWindowMaskIntegrationContext> context;
    catalog::CatalogListWidget* list{};
    editor::LocalMaskController* controller{};
};

TEST(MainWindowLocalMaskCapabilityTest, OptionalPortsAbsentDoesNotCreateMaskControls)
{
    MainWindowMaskIntegrationContext context(false);
    EXPECT_EQ(nullptr, context.window->findChild<QAction*>(QStringLiteral("localMaskAction")));
    EXPECT_EQ(nullptr, context.window->findChild<editor::LocalMaskController*>());
    EXPECT_EQ(nullptr, context.window->findChild<editor::LocalMaskPanel*>());
}

TEST_F(MainWindowLocalMaskTest, FlushesDraftForRotateAndUsesAggregateMenuAndPanelHistory)
{
    draft();
    exposure("1.25");
    action("rotateClockwiseAction")->trigger();
    auto snapshot = context->editorOrchestrator->editorSnapshot();
    ASSERT_FALSE(snapshot.localMaskDraft);
    ASSERT_EQ(1U, snapshot.sourceFixedLocalMasks.masks.size());
    EXPECT_FLOAT_EQ(1.25F, snapshot.sourceFixedLocalMasks.masks.front().exposureEv);
    EXPECT_FALSE(controller->readiness().entered);
    action("undoDevelopAction")->trigger();
    snapshot = context->editorOrchestrator->editorSnapshot();
    EXPECT_EQ(core::types::RightAngleRotation::None, snapshot.params.rightAngleRotation);
    ASSERT_EQ(1U, snapshot.sourceFixedLocalMasks.masks.size());
    action("undoDevelopAction")->trigger();
    EXPECT_TRUE(context->editorOrchestrator->editorSnapshot().sourceFixedLocalMasks.masks.empty());
    action("redoDevelopAction")->trigger();
    ASSERT_EQ(1U, context->editorOrchestrator->editorSnapshot().sourceFixedLocalMasks.masks.size());
    auto params = context->editorOrchestrator->editorSnapshot().params;
    params.exposureEv = 0.75F;
    ASSERT_TRUE(context->editorOrchestrator->updateDevelopParams({params}).hasValue());
    action("localMaskAction")->trigger();
    ASSERT_TRUE(waitForMaskIntegrationCondition([&] { return controller->readiness().parentReady; }, 5000));
    click("Undo");
    ASSERT_TRUE(waitForMaskIntegrationCondition(
        [&] { return context->window->findChild<QSlider*>(QStringLiteral("exposureSlider"))->value() == 0; }));
    EXPECT_FLOAT_EQ(0.0F, context->editorOrchestrator->editorSnapshot().params.exposureEv);
    click("Redo");
    ASSERT_TRUE(waitForMaskIntegrationCondition(
        [&] { return context->window->findChild<QSlider*>(QStringLiteral("exposureSlider"))->value() == 75; }));
    EXPECT_FLOAT_EQ(0.75F, context->editorOrchestrator->editorSnapshot().params.exposureEv);
}

TEST_F(MainWindowLocalMaskTest, InvalidExposureBlocksNavigationCloseGlobalAndSaveUntilExplicitCancel)
{
    draft();
    exposure("nan");
    const auto before = context->editorOrchestrator->editorSnapshot();
    list->setCurrentRow(1);
    QApplication::processEvents();
    EXPECT_EQ(before.photoId, context->editorOrchestrator->editorSnapshot().photoId);
    EXPECT_EQ(0, list->currentRow());
    EXPECT_TRUE(controller->readiness().ownDraft);
    QCloseEvent close;
    QApplication::sendEvent(context->window.get(), &close);
    EXPECT_FALSE(close.isAccepted());
    action("rotateClockwiseAction")->trigger();
    auto* slider = context->window->findChild<QSlider*>(QStringLiteral("exposureSlider"));
    ASSERT_NE(nullptr, slider);
    slider->setValue(80);
    QApplication::processEvents();
    auto state = context->editorOrchestrator->editorSnapshot();
    EXPECT_EQ(before.params, state.params);
    EXPECT_FALSE(state.adjustmentActive);
    EXPECT_EQ(0, slider->value());
    EXPECT_EQ(before.localMaskDraft, state.localMaskDraft);
    EXPECT_FALSE(action("saveDevelopAction")->isEnabled());
    EXPECT_FALSE(action("undoDevelopAction")->isEnabled());
    click("Cancel");
    ASSERT_FALSE(context->editorOrchestrator->editorSnapshot().localMaskDraft);
    list->setCurrentRow(1);
    ASSERT_TRUE(waitForMaskIntegrationCondition(
        [&] { return context->editorOrchestrator->editorSnapshot().photoId.value == context->photoIds[1].value; }));
}

TEST_F(MainWindowLocalMaskTest, BeforeAndCropTransitionsApplyOwnDraftAndRetainIndependentGeometry)
{
    draft();
    exposure("1.0");
    action("beforePreviewAction")->trigger();
    ASSERT_TRUE(waitForMaskIntegrationCondition([&] { return context->presentation.comparison.enabled; }));
    EXPECT_FALSE(context->editorOrchestrator->editorSnapshot().localMaskDraft);
    EXPECT_FALSE(controller->readiness().entered);
    EXPECT_TRUE(action("beforePreviewAction")->isChecked());
    action("localMaskAction")->trigger();
    ASSERT_TRUE(waitForMaskIntegrationCondition([&] { return controller->readiness().mutationReady; }, 5000));
    EXPECT_FALSE(action("beforePreviewAction")->isChecked());
    click("Radial");
    ASSERT_TRUE(controller->readiness().ownDraft);
    exposure("-0.5");
    action("cropPreviewAction")->trigger();
    ASSERT_TRUE(waitForMaskIntegrationCondition([&] { return context->presentation.cropEditing.enabled; }));
    EXPECT_FALSE(controller->readiness().entered);
    const auto state = context->editorOrchestrator->editorSnapshot();
    EXPECT_FALSE(state.localMaskDraft);
    ASSERT_EQ(2U, state.sourceFixedLocalMasks.masks.size());
    EXPECT_TRUE(
        std::holds_alternative<core::types::RadialGradientMask>(state.sourceFixedLocalMasks.masks.back().geometry));
}

TEST_F(MainWindowLocalMaskTest, ForeignDraftBlocksTransitionsAndIsNotCancelledOnDestruction)
{
    action("localMaskAction")->trigger();
    ASSERT_TRUE(waitForMaskIntegrationCondition([&] { return controller->readiness().mutationReady; }, 5000));
    const auto state = context->editorOrchestrator->editorSnapshot();
    c::BeginLocalMaskEditCommand command;
    command.target = {state.photoId, state.contentRevision};
    command.projectionId = state.maskProjection->projectionId;
    command.kind = c::NewLocalMaskKind::LinearGradient;
    const auto result = context->editorOrchestrator->beginLocalMaskEdit(command);
    ASSERT_TRUE(result.hasValue());
    QApplication::processEvents();
    const auto foreign = context->editorOrchestrator->editorSnapshot().localMaskDraft;
    ASSERT_TRUE(foreign);
    EXPECT_FALSE(controller->readiness().ownDraft);
    action("rotateClockwiseAction")->trigger();
    list->setCurrentRow(1);
    EXPECT_EQ(state.params, context->editorOrchestrator->editorSnapshot().params);
    EXPECT_EQ(foreign, context->editorOrchestrator->editorSnapshot().localMaskDraft);
    context->window.reset();
    EXPECT_EQ(foreign, context->editorOrchestrator->editorSnapshot().localMaskDraft);
}

TEST_F(MainWindowLocalMaskTest, PhotoNavigationDiscardsUnacknowledgedBeforeCommand)
{
    action("beforePreviewAction")->trigger();
    ASSERT_TRUE(action("beforePreviewAction")->isChecked());
    list->setCurrentRow(1);
    ASSERT_TRUE(waitForMaskIntegrationCondition(
        [&] {
            return context->presentation.selectedPhotoId == c::ClientPhotoId{context->photoIds[1].value} &&
                   context->presentation.currentFrame.has_value();
        },
        5000));
    EXPECT_FALSE(action("beforePreviewAction")->isChecked());
    EXPECT_FALSE(action("splitPreviewAction")->isChecked());
    EXPECT_FALSE(context->presentation.comparison.enabled);
    action("beforePreviewAction")->trigger();
    ASSERT_TRUE(
        waitForMaskIntegrationCondition([&] { return context->presentation.comparison.baselineFrame.has_value(); }));
    EXPECT_TRUE(action("beforePreviewAction")->isChecked());
    EXPECT_EQ(c::ClientPhotoId{context->photoIds[1].value}, context->presentation.comparison.baselineFrame->photoId);
}

TEST_F(MainWindowLocalMaskTest, ToolOwnsDetailAcrossDraftPendingResizeAndKeepsOutputCropAnalysisSeparate)
{
    auto params = context->editorOrchestrator->editorSnapshot().params;
    params.crop = {0.1, 0.2, 0.8, 0.7};
    ASSERT_TRUE(context->editorOrchestrator->updateDevelopParams({params}).hasValue());
    ASSERT_TRUE(waitForMaskIntegrationCondition([&] {
        const auto& frame = context->presentation.currentFrame;
        return frame && frame->analysis && frame->frameProjection && frame->frameProjection->canonicalRegion.x > 0 &&
               frame->frameProjection->canonicalRegion.y > 0;
    }));
    action("hardClippingOverlayAction")->setChecked(true);
    auto* view = context->window->findChild<editor::PreviewWidget*>();
    ASSERT_NE(nullptr, view);
    ASSERT_TRUE(view->hasHardClippingOverlay());
    std::optional<c::PreviewEditableSourceFrameSnapshot> lastTool;
    std::optional<c::PreviewDetailFrameSnapshot> lastChild;
    QObject observer;
    QObject::connect(controller,
                     &editor::LocalMaskController::toolFrameAvailable,
                     context->window.get(),
                     [&](const auto& frame) { lastTool = frame; });
    QObject::connect(controller,
                     &editor::LocalMaskController::detailFrameAvailable,
                     context->window.get(),
                     [&](const auto& frame) { lastChild = frame; });
    action("localMaskAction")->trigger();
    ASSERT_TRUE(waitForMaskIntegrationCondition([&] { return controller->readiness().parentReady; }, 5000));
    ASSERT_TRUE(lastTool);
    ASSERT_TRUE(lastTool->frameProjection);
    const auto full = lastTool->frameProjection->canonicalFullGeometry;
    EXPECT_EQ((core::types::PixelRect{0, 0, full.width, full.height}), lastTool->frameProjection->canonicalRegion);
    EXPECT_FALSE(view->hasHardClippingOverlay());
    EXPECT_EQ(QStringLiteral("Histogram: output crop"),
              context->window->findChild<QLabel*>(QStringLiteral("histogramContextLabel"))->text());
    action("previewPixelsAction")->trigger();
    ASSERT_TRUE(waitForMaskIntegrationCondition([&] { return view->hasSourceDetailPreview(); }, 5000));
    ASSERT_TRUE(lastChild);
    ASSERT_TRUE(lastChild->exactParent);
    EXPECT_EQ(c::PreviewFrameRole::EditableTool, lastChild->exactParent->context.role);
    const auto initialParent = lastChild->exactParent->context.requestId;
    const auto scale = view->presentationScale();
    EXPECT_NEAR(1.0 / view->devicePixelRatioF(), scale, 1e-9);
    click("Linear");
    ASSERT_TRUE(controller->readiness().ownDraft);
    const auto session = context->editorOrchestrator->editorSnapshot().localMaskDraft->sessionId;
    auto* overlay = context->window->findChild<editor::LocalMaskOverlay*>();
    ASSERT_NE(nullptr, overlay);
    const auto point = [&](double x, double y) {
        const auto target = view->presentationImageRect();
        return target.topLeft() + QPointF(target.width() * x, target.height() * y);
    };
    const auto send = [&](QEvent::Type type, QPointF position, Qt::MouseButtons buttons) {
        QMouseEvent event(type,
                          position,
                          position,
                          view->mapToGlobal(position.toPoint()),
                          type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton,
                          buttons,
                          Qt::NoModifier);
        QApplication::sendEvent(overlay, &event);
    };
    send(QEvent::MouseButtonPress, point(0.25, 0.5), Qt::LeftButton);
    send(QEvent::MouseMove, point(0.3, 0.5), Qt::LeftButton);
    context->window->resize(1180, 820);
    QApplication::processEvents();
    send(QEvent::MouseMove, point(0.4, 0.55), Qt::LeftButton);
    send(QEvent::MouseButtonRelease, point(0.4, 0.55), Qt::NoButton);
    const auto state = context->editorOrchestrator->editorSnapshot();
    ASSERT_TRUE(state.localMaskDraft);
    EXPECT_EQ(session, state.localMaskDraft->sessionId);
    EXPECT_NEAR(
        0.4, std::get<core::types::LinearGradientMask>(state.localMaskDraft->projectedMask.geometry).start.x, 0.025);
    EXPECT_TRUE(state.sourceFixedLocalMasks.masks.empty());
    ASSERT_TRUE(waitForMaskIntegrationCondition(
        [&] {
            return controller->readiness().parentReady && view->hasSourceDetailPreview() && lastChild->exactParent &&
                   lastChild->exactParent->context.requestId != initialParent && lastChild->capturedContext &&
                   lastChild->capturedContext->draftIdentity &&
                   lastChild->capturedContext->draftIdentity->draftRevision == state.localMaskDraft->draftRevision;
        },
        5000));
    EXPECT_DOUBLE_EQ(scale, view->presentationScale());
    EXPECT_FALSE(view->isFitToWindow());
    EXPECT_FALSE(view->hasHardClippingOverlay());
    EXPECT_FALSE(context->presentation.cropEditing.enabled);
    EXPECT_EQ(lastTool->capturedContext.requestId, lastChild->exactParent->context.requestId);
    RecordProperty("devicePixelRatio", view->devicePixelRatioF());
    RecordProperty("physicalScale", view->presentationScale());
    click("Cancel");
    action("localMaskAction")->trigger();
    ASSERT_TRUE(waitForMaskIntegrationCondition(
        [&] {
            return !controller->readiness().entered && context->presentation.currentFrame &&
                   view->hasHardClippingOverlay();
        },
        5000));
}

TEST_F(MainWindowLocalMaskTest, ValidDraftAppliesBeforeNavigationAndGlobalBeginEndRemainPaired)
{
    draft();
    exposure("0.75");
    auto* slider = context->window->findChild<QSlider*>(QStringLiteral("exposureSlider"));
    ASSERT_NE(nullptr, slider);
    slider->setValue(50);
    ASSERT_TRUE(waitForMaskIntegrationCondition([&] {
        const auto state = context->editorOrchestrator->editorSnapshot();
        return !state.adjustmentActive && !state.localMaskDraft && state.params.exposureEv == 0.5F;
    }));
    const auto committed = context->editorOrchestrator->editorSnapshot();
    ASSERT_EQ(1U, committed.sourceFixedLocalMasks.masks.size());
    EXPECT_FLOAT_EQ(0.75F, committed.sourceFixedLocalMasks.masks.front().exposureEv);
    action("localMaskAction")->trigger();
    ASSERT_TRUE(waitForMaskIntegrationCondition([&] { return controller->readiness().mutationReady; }, 5000));
    click("Radial");
    exposure("-0.25");
    list->setCurrentRow(1);
    ASSERT_TRUE(waitForMaskIntegrationCondition(
        [&] { return context->editorOrchestrator->editorSnapshot().photoId.value == context->photoIds[1].value; }));
    list->setCurrentRow(0);
    ASSERT_TRUE(waitForMaskIntegrationCondition(
        [&] { return context->editorOrchestrator->editorSnapshot().photoId.value == context->photoIds[0].value; }));
    const auto restored = context->editorOrchestrator->editorSnapshot();
    ASSERT_EQ(2U, restored.sourceFixedLocalMasks.masks.size());
    EXPECT_FLOAT_EQ(-0.25F, restored.sourceFixedLocalMasks.masks.back().exposureEv);
    EXPECT_FLOAT_EQ(0.5F, restored.params.exposureEv);
    EXPECT_FALSE(restored.localMaskDraft);
}

class MaskFeedbackDisplayProfiles final : public platform::IDisplayProfileService
{
public:
    // 목적: 검수용 MainWindow가 선택할 deterministic display 제공
    // 입력: 없음
    // 출력: 단일 test monitor
    std::optional<std::vector<platform::DisplayTargetSnapshot>> displayTargets() const override
    {
        return std::vector<platform::DisplayTargetSnapshot>{{{"mask-feedback"}, {0, 0, 1920, 1080}, true}};
    }
    // 목적: monitor 교체 없이 ICC profile generation 변경 재현
    // 입력: targetId: test resolver가 선택한 monitor
    // 출력: 현재 test color space의 owned ICC payload
    platform::DisplayProfileResult displayProfile(const platform::DisplayTargetId& targetId) const override
    {
        const auto bytes = QColorSpace(space).iccProfile();
        return platform::DisplayProfileSnapshot{
            targetId,
            {reinterpret_cast<const std::uint8_t*>(bytes.constData()),
             reinterpret_cast<const std::uint8_t*>(bytes.constData()) + bytes.size()}};
    }
    QColorSpace::NamedColorSpace space{QColorSpace::SRgb};
};

TEST(MainWindowLocalMaskPresentationTest, PendingLinearRadialPhotoAndIccSurviveWhileParentRemainsSuspended)
{
    MaskFeedbackDisplayProfiles profiles;
    MainWindowMaskIntegrationContext context(
        true, &profiles, [](const QScreen&, const platform::IDisplayProfileService&) {
            return std::optional{platform::DisplayTargetId{"mask-feedback"}};
        });
    context.window->resize(1100, 780);
    context.window->show();
    auto* list = context.window->findChild<catalog::CatalogListWidget*>();
    auto* controller = context.window->findChild<editor::LocalMaskController*>();
    auto* view = context.window->findChild<editor::PreviewWidget*>();
    ASSERT_NE(nullptr, list);
    ASSERT_NE(nullptr, controller);
    ASSERT_NE(nullptr, view);
    list->setCurrentRow(0);
    ASSERT_TRUE(waitForMaskIntegrationCondition([&] { return controller->readiness().entryAllowed; }));
    context.window->findChild<QAction*>(QStringLiteral("localMaskAction"))->trigger();
    ASSERT_TRUE(waitForMaskIntegrationCondition([&] { return controller->readiness().mutationReady; }, 5000));
    view->zoomIn();
    const auto sample = [&] {
        const auto target = view->presentationImageRect().intersected(QRectF(view->rect()));
        const auto point =
            (target.topLeft() + QPointF(target.width() * 0.1, target.height() * 0.1)) * view->devicePixelRatioF();
        return view->grab().toImage().pixelColor(point.toPoint());
    };
    for (const char* shape : {"Linear", "Radial"})
    {
        const auto previous = sample();
        const auto scale = view->presentationScale();
        context.window->findChild<QPushButton*>(QStringLiteral("localMask") + QString::fromLatin1(shape))->click();
        ASSERT_TRUE(controller->readiness().ownDraft);
        EXPECT_FALSE(controller->readiness().parentReady);
        EXPECT_EQ(previous, sample());
        const auto session = context.editorOrchestrator->editorSnapshot().localMaskDraft->sessionId;
        profiles.space = profiles.space == QColorSpace::SRgb ? QColorSpace::AdobeRgb : QColorSpace::SRgb;
        QShowEvent profileChanged;
        QApplication::sendEvent(context.window.get(), &profileChanged);
        EXPECT_FALSE(controller->readiness().parentReady);
        EXPECT_NE(previous, sample());
        EXPECT_DOUBLE_EQ(scale, view->presentationScale());
        auto* slider = context.window->findChild<QSlider*>(QStringLiteral("localMaskExposureSlider"));
        ASSERT_NE(nullptr, slider);
        ASSERT_TRUE(slider->isEnabled());
        slider->setValue(125);
        const auto state = context.editorOrchestrator->editorSnapshot();
        ASSERT_TRUE(state.localMaskDraft);
        EXPECT_EQ(session, state.localMaskDraft->sessionId);
        EXPECT_FLOAT_EQ(1.25F, state.localMaskDraft->projectedMask.exposureEv);
        EXPECT_TRUE(state.sourceFixedLocalMasks.masks.empty());
        ASSERT_TRUE(waitForMaskIntegrationCondition([&] { return controller->readiness().parentReady; }, 5000));
        context.window->findChild<QPushButton*>(QStringLiteral("localMaskCancel"))->click();
        ASSERT_TRUE(waitForMaskIntegrationCondition([&] { return controller->readiness().mutationReady; }, 5000));
    }
    RecordProperty("devicePixelRatio", view->devicePixelRatioF());
}

}  // namespace
}  // namespace flexraw::ui::mainwindow
