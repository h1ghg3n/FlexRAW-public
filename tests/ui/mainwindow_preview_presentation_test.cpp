#include <algorithm>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

#include <QAction>
#include <QApplication>
#include <QColor>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QImage>
#include <QKeyEvent>
#include <QLabel>
#include <QMenuBar>
#include <QMouseEvent>
#include <QSettings>
#include <QSlider>
#include <QStatusBar>
#include <QTemporaryDir>
#include <QThread>
#include <QToolButton>

#include <gtest/gtest.h>

#include "catalog_editor_facade.h"
#include "catalog_orchestrator.h"
#include "catalog_session_orchestrator.h"
#include "catalog_thumbnail_orchestrator.h"
#include "catalog_thumbnail_pipeline.h"
#include "display_frame_qt_adapter.h"
#include "edge_drawer_workspace.h"
#include "editor_orchestrator.h"
#include "editor_settings.h"
#include "export_orchestrator.h"
#include "export_pipeline.h"
#include "geometry_processing.h"
#include "mainwindow.h"
#include "preview_orchestrator.h"
#include "preview_pipeline.h"
#include "preview_widget.h"
#include "qt_export_client_adapter.h"
#include "qt_export_settings_adapter.h"
#include "qt_source_resolution_event_source.h"
#include "qt_worker_profile_settings_adapter.h"
#include "test_path_identity_service.h"
#include "test_preset_client.h"

namespace flexraw::ui::mainwindow
{
namespace
{

class MainWindowPreviewPipeline final : public core::orchestration::IPreviewPipeline
{
public:
    // 목적: MainWindow contract consumer test용 deterministic Preview frame과 analysis 생성
    // 입력: request/tier/cancellationToken: identity와 cancellation contract를 위한 context
    // 출력: known-color 2x1 image와 fixed histogram/clipping
    [[nodiscard]] core::orchestration::PreviewPipelineResult render(
        const core::orchestration::PreviewRequest& request,
        core::orchestration::PreviewTier,
        const core::types::CancellationToken& cancellationToken) override
    {
        if (cancellationToken.isCancellationRequested())
        {
            return core::orchestration::PreviewPipelineResult::failure(
                {core::types::ErrorCode::Cancelled, QStringLiteral("MainWindow Preview test request was cancelled.")});
        }
        if (request.detailRegion.has_value())
        {
            QImage detail(static_cast<int>(request.detailRegion->width),
                          static_cast<int>(request.detailRegion->height),
                          QImage::Format_RGBA8888);
            detail.fill(Qt::green);
            return core::orchestration::PreviewPipelineResult::success(
                {std::move(detail), {}, {}, {}, {}, QSize(2, 1)});
        }
        QImage image(2, 1, QImage::Format_RGBA8888);
        image.setPixelColor(0, 0, QColor(10, 20, 30));
        image.setPixelColor(1, 0, QColor(40, 50, 60));
        if (request.params.exposureEv != 0.0F)
        {
            image.fill(Qt::blue);
        }
        core::develop::ImageHistogram histogram;
        histogram.red[10] = 2;
        histogram.pixelCount = 2;
        core::develop::ClippingSummary clipping;
        clipping.highlightPixelCount = request.params.exposureEv == 0.0F ? 0 : 2;
        clipping.pixelCount = 2;
        clipping.nearHighlightPixelCount = request.params.exposureEv == 0.0F ? 1 : 0;
        core::develop::HardClippingMap hardClippingMap{
            2,
            1,
            std::make_shared<const std::vector<std::uint8_t>>(
                std::vector<std::uint8_t>{request.params.exposureEv == 0.0F ? std::uint8_t{0x00} : std::uint8_t{0x0A}}),
        };
        return core::orchestration::PreviewPipelineResult::success(
            {std::move(image), std::move(histogram), clipping, {}, std::move(hardClippingMap), QSize(2, 1)});
    }
};

// 목적: Qt event를 처리하며 MainWindow Preview presentation predicate를 bounded wait
// 입력: condition: widget 상태 predicate, timeoutMs: 제한 시간
// 출력: 제한 시간 안에 condition이 true이면 true
[[nodiscard]] bool waitForCondition(const std::function<bool()>& condition, int timeoutMs = 3000)
{
    QElapsedTimer timeout;
    timeout.start();
    while (timeout.elapsed() < timeoutMs)
    {
        if (condition())
        {
            return true;
        }
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        QThread::msleep(1);
    }
    return condition();
}

// 목적: Qt test dependency 없이 MainWindow PreviewWidget에 pointer event 전달
// 입력: widget: event 대상, type/position/button/buttons: pointer event 정보
// 출력: synchronous event handler 실행
void sendMouseEvent(editor::PreviewWidget& widget,
                    QEvent::Type type,
                    const QPoint& position,
                    Qt::MouseButton button,
                    Qt::MouseButtons buttons)
{
    QMouseEvent event(type, QPointF(position), QPointF(widget.mapToGlobal(position)), button, buttons, Qt::NoModifier);
    QApplication::sendEvent(&widget, &event);
}

TEST(MainWindowPreviewPresentationTest, ConsumesFrameThroughQtFreePreviewContract)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const QString sourcePath = QDir(directory.path()).filePath(QStringLiteral("presented.jpg"));
    const QString otherSourcePath = QDir(directory.path()).filePath(QStringLiteral("other.jpg"));
    const QString catalogPath = QDir(directory.path()).filePath(QStringLiteral("presented.flexraw-catalog"));
    QImage source(2, 1, QImage::Format_RGB32);
    source.fill(Qt::white);
    ASSERT_TRUE(source.save(sourcePath));
    ASSERT_TRUE(source.save(otherSourcePath));

    core::orchestration::PreviewOrchestrator previewOrchestrator(std::make_unique<MainWindowPreviewPipeline>());
    core::orchestration::CatalogOrchestrator catalogOrchestrator;
    ASSERT_TRUE(catalogOrchestrator.openCatalog(catalogPath).hasValue());
    core::orchestration::CatalogThumbnailOrchestrator catalogThumbnailOrchestrator(
        std::make_unique<core::orchestration::FileCatalogThumbnailPipeline>());
    core::orchestration::EditorOrchestrator editorOrchestrator(previewOrchestrator, catalogOrchestrator);
    core::orchestration::CatalogSessionOrchestrator catalogSessionOrchestrator(catalogOrchestrator, editorOrchestrator);
    core::orchestration::QtSourceResolutionEventSource sourceResolutionEventSource(catalogOrchestrator);
    facade::CatalogEditorFacade catalogEditorFacade(catalogOrchestrator,
                                                    catalogSessionOrchestrator,
                                                    catalogThumbnailOrchestrator,
                                                    editorOrchestrator,
                                                    sourceResolutionEventSource);
    core::orchestration::ExportOrchestrator exportOrchestrator(
        std::make_unique<core::orchestration::FileExportPipeline>(::flexraw::test::testPathIdentityService()));
    QSettings applicationSettings(QDir(directory.path()).filePath(QStringLiteral("settings.ini")),
                                  QSettings::IniFormat);
    settings::EditorSettings(applicationSettings).saveWorkspaceLayoutMode(settings::WorkspaceLayoutMode::EdgeDrawer);
    settings::QtWorkerProfileSettingsAdapter workerProfiles(applicationSettings);
    settings::QtExportSettingsAdapter exportDefaults(applicationSettings);
    export_::QtExportClientAdapter exportAdapter(exportOrchestrator, workerProfiles);
    MainWindow window(catalogEditorFacade,
                      ::flexraw::ui::test_support::emptyPresetClient(),
                      exportAdapter,
                      exportAdapter,
                      exportDefaults,
                      applicationSettings,
                      workerProfiles);
    auto* workspace = window.findChild<EdgeDrawerWorkspace*>(QStringLiteral("edgeDrawerWorkspace"));
    auto* catalogDrawerToggle = window.findChild<QToolButton*>(QStringLiteral("catalogDrawerToggleButton"));
    ASSERT_NE(nullptr, workspace);
    ASSERT_NE(nullptr, catalogDrawerToggle);
    EXPECT_EQ(settings::WorkspaceLayoutMode::EdgeDrawer, workspace->layoutMode());
    EXPECT_FALSE(catalogDrawerToggle->isHidden());
    auto* previewWidget = window.findChild<editor::PreviewWidget*>();
    ASSERT_NE(nullptr, previewWidget);
    auto* highlightClippingIndicator = window.findChild<QLabel*>(QStringLiteral("highlightClippingIndicator"));
    ASSERT_NE(nullptr, highlightClippingIndicator);
    auto* exposureSlider = window.findChild<QSlider*>(QStringLiteral("exposureSlider"));
    ASSERT_NE(nullptr, exposureSlider);
    auto* fitAction = window.findChild<QAction*>(QStringLiteral("fitPreviewAction"));
    auto* previewPixelsAction = window.findChild<QAction*>(QStringLiteral("previewPixelsAction"));
    auto* zoomInAction = window.findChild<QAction*>(QStringLiteral("zoomPreviewInAction"));
    auto* zoomOutAction = window.findChild<QAction*>(QStringLiteral("zoomPreviewOutAction"));
    auto* hardClippingOverlayAction = window.findChild<QAction*>(QStringLiteral("hardClippingOverlayAction"));
    auto* distractionFreeAction = window.findChild<QAction*>(QStringLiteral("distractionFreeWorkspaceAction"));
    auto* beforeAction = window.findChild<QAction*>(QStringLiteral("beforePreviewAction"));
    auto* splitAction = window.findChild<QAction*>(QStringLiteral("splitPreviewAction"));
    auto* cropAction = window.findChild<QAction*>(QStringLiteral("cropPreviewAction"));
    auto* resetCropAction = window.findChild<QAction*>(QStringLiteral("resetCropAction"));
    auto* rotateCounterclockwiseAction = window.findChild<QAction*>(QStringLiteral("rotateCounterclockwiseAction"));
    auto* rotateClockwiseAction = window.findChild<QAction*>(QStringLiteral("rotateClockwiseAction"));
    auto* applyCropButton = window.findChild<QToolButton*>(QStringLiteral("applyCropButton"));
    auto* cropContextStrip = window.findChild<QWidget*>(QStringLiteral("cropContextStrip"));
    ASSERT_NE(nullptr, fitAction);
    ASSERT_NE(nullptr, previewPixelsAction);
    ASSERT_NE(nullptr, zoomInAction);
    ASSERT_NE(nullptr, zoomOutAction);
    ASSERT_NE(nullptr, hardClippingOverlayAction);
    ASSERT_NE(nullptr, distractionFreeAction);
    ASSERT_NE(nullptr, beforeAction);
    ASSERT_NE(nullptr, splitAction);
    ASSERT_NE(nullptr, cropAction);
    ASSERT_NE(nullptr, resetCropAction);
    ASSERT_NE(nullptr, rotateCounterclockwiseAction);
    ASSERT_NE(nullptr, rotateClockwiseAction);
    ASSERT_NE(nullptr, applyCropButton);
    ASSERT_NE(nullptr, cropContextStrip);
    EXPECT_FALSE(fitAction->shortcut().isEmpty());
    EXPECT_FALSE(previewPixelsAction->shortcut().isEmpty());
    EXPECT_FALSE(zoomInAction->shortcuts().isEmpty());
    EXPECT_FALSE(zoomOutAction->shortcuts().isEmpty());
    EXPECT_FALSE(hardClippingOverlayAction->shortcut().isEmpty());
    EXPECT_FALSE(hardClippingOverlayAction->isChecked());
    EXPECT_FALSE(rotateCounterclockwiseAction->shortcut().isEmpty());
    EXPECT_FALSE(rotateClockwiseAction->shortcut().isEmpty());
    const core::catalog::CatalogEntry entry{
        {sourcePath,
         QStringLiteral("jpg"),
         QStringLiteral("presented.jpg"),
         core::types::SupportedFileKind::RasterImage},
        core::types::FileScanStatus::Ready,
    };

    ASSERT_TRUE(catalogEditorFacade.setPreviewViewport({{640, 480}}).hasValue());
    ASSERT_TRUE(
        catalogEditorFacade
            .activateSource(
                {sourcePath.toUtf8().toStdString(), "jpg", "presented.jpg", core::client::CatalogFileKind::RasterImage})
            .hasValue());

    ASSERT_TRUE(waitForCondition([previewWidget] {
        return previewWidget->text().isEmpty() && !previewWidget->pixmap(Qt::ReturnByValue).isNull();
    }));
    const core::client::ClientPhotoId originalPhotoId = catalogEditorFacade.editorSnapshot().photoId;
    EXPECT_EQ(QStringLiteral("H △ 50.0%"), highlightClippingIndicator->text());
    EXPECT_EQ(QStringLiteral("near"), highlightClippingIndicator->property("clippingState").toString());
    EXPECT_TRUE(window.statusBar()->currentMessage().contains(QStringLiteral("presented.jpg")));

    const QPoint sample(previewWidget->width() / 4, previewWidget->height() / 2);
    const QColor fittedColor = previewWidget->pixmap(Qt::ReturnByValue).toImage().pixelColor(sample);
    EXPECT_TRUE(previewPixelsAction->isEnabled());
    previewPixelsAction->trigger();
    ASSERT_TRUE(waitForCondition([&editorOrchestrator] { return editorOrchestrator.previewDetailState().enabled; }));
    ASSERT_TRUE(waitForCondition([previewWidget] { return previewWidget->hasSourceDetailPreview(); }));
    EXPECT_EQ(QColor(Qt::green),
              previewWidget->pixmap(Qt::ReturnByValue)
                  .toImage()
                  .pixelColor({previewWidget->width() / 2, previewWidget->height() / 2}));
    EXPECT_NE(previewWidget->pixmap(Qt::ReturnByValue).toImage().pixelColor(sample), fittedColor);
    fitAction->trigger();
    ASSERT_TRUE(waitForCondition([&editorOrchestrator] { return !editorOrchestrator.previewDetailState().enabled; }));
    EXPECT_EQ(previewWidget->pixmap(Qt::ReturnByValue).toImage().pixelColor(sample), fittedColor);

    const QPoint exposurePosition(exposureSlider->width() - 2, exposureSlider->height() / 2);
    const QPoint exposureGlobalPosition = exposureSlider->mapToGlobal(exposurePosition);
    QMouseEvent exposurePress(QEvent::MouseButtonPress,
                              QPointF(exposurePosition),
                              QPointF(exposureGlobalPosition),
                              Qt::LeftButton,
                              Qt::LeftButton,
                              Qt::NoModifier);
    QApplication::sendEvent(exposureSlider, &exposurePress);
    EXPECT_EQ(QStringLiteral("pending"), highlightClippingIndicator->property("clippingState").toString());
    QMouseEvent exposureRelease(QEvent::MouseButtonRelease,
                                QPointF(exposurePosition),
                                QPointF(exposureGlobalPosition),
                                Qt::LeftButton,
                                Qt::NoButton,
                                Qt::NoModifier);
    QApplication::sendEvent(exposureSlider, &exposureRelease);
    EXPECT_GT(catalogEditorFacade.editorSnapshot().params.exposureEv, 0.0F);
    ASSERT_TRUE(waitForCondition([previewWidget, sample] {
        return previewWidget->pixmap(Qt::ReturnByValue).toImage().pixelColor(sample) == QColor(Qt::blue);
    }));
    ASSERT_TRUE(waitForCondition(
        [highlightClippingIndicator] { return highlightClippingIndicator->text() == QStringLiteral("H ! 100.0%"); }));
    EXPECT_EQ(QStringLiteral("hard"), highlightClippingIndicator->property("clippingState").toString());
    EXPECT_TRUE(previewWidget->hasHardClippingOverlay());
    hardClippingOverlayAction->trigger();
    ASSERT_TRUE(waitForCondition([previewWidget, sample] {
        return previewWidget->pixmap(Qt::ReturnByValue).toImage().pixelColor(sample) == QColor(Qt::red);
    }));
    EXPECT_TRUE(previewWidget->isHardClippingOverlayVisible());
    EXPECT_EQ(QStringLiteral("hard"), highlightClippingIndicator->property("clippingState").toString());
    ASSERT_TRUE(catalogEditorFacade.beginAdjustment().hasValue());
    core::client::EditorDevelopParams interactiveParams = catalogEditorFacade.editorSnapshot().params;
    interactiveParams.exposureEv += 0.1F;
    ASSERT_TRUE(catalogEditorFacade.updateDevelopParams({interactiveParams}).hasValue());
    ASSERT_TRUE(waitForCondition([previewWidget] { return !previewWidget->hasHardClippingOverlay(); }));
    EXPECT_EQ(QStringLiteral("pending"), highlightClippingIndicator->property("clippingState").toString());
    ASSERT_TRUE(catalogEditorFacade.endAdjustment().hasValue());
    ASSERT_TRUE(waitForCondition([previewWidget, sample] {
        return previewWidget->hasHardClippingOverlay() &&
               previewWidget->pixmap(Qt::ReturnByValue).toImage().pixelColor(sample) == QColor(Qt::red);
    }));
    hardClippingOverlayAction->trigger();
    ASSERT_TRUE(waitForCondition([previewWidget, sample] {
        return previewWidget->pixmap(Qt::ReturnByValue).toImage().pixelColor(sample) == QColor(Qt::blue);
    }));
    EXPECT_FALSE(previewWidget->isHardClippingOverlayVisible());
    splitAction->trigger();
    ASSERT_TRUE(waitForCondition([previewWidget, fittedColor, sample] {
        return previewWidget->pixmap(Qt::ReturnByValue).toImage().pixelColor(sample) == fittedColor;
    }));
    EXPECT_EQ(
        previewWidget->pixmap(Qt::ReturnByValue).toImage().pixelColor({previewWidget->width() * 3 / 4, sample.y()}),
        QColor(Qt::blue));
    beforeAction->trigger();
    EXPECT_TRUE(beforeAction->isChecked());
    EXPECT_FALSE(splitAction->isChecked());
    beforeAction->trigger();
    EXPECT_EQ(previewWidget->pixmap(Qt::ReturnByValue).toImage().pixelColor(sample), QColor(Qt::blue));
    hardClippingOverlayAction->trigger();
    ASSERT_TRUE(waitForCondition([previewWidget, sample] {
        return previewWidget->pixmap(Qt::ReturnByValue).toImage().pixelColor(sample) == QColor(Qt::red);
    }));

    ASSERT_TRUE(waitForCondition([cropAction] { return cropAction->isEnabled(); }));
    const QRect applicationBarGeometry = window.menuBar()->geometry();
    const QSize previewSizeBeforeCrop = previewWidget->size();
    cropAction->trigger();
    ASSERT_TRUE(waitForCondition([previewWidget] { return previewWidget->isCropEditing(); }));
    EXPECT_FALSE(previewWidget->isHardClippingOverlayVisible());
    ASSERT_TRUE(waitForCondition([workspace] { return workspace->isCropContextStripOpen(); }));
    EXPECT_FALSE(cropContextStrip->isHidden());
    EXPECT_EQ(applicationBarGeometry, window.menuBar()->geometry());
    EXPECT_EQ(previewSizeBeforeCrop, previewWidget->size());
    EXPECT_EQ(qreal(cropContextStrip->height()), previewWidget->presentationViewport().top());
    const QRectF viewportBeforeDistractionFree = previewWidget->presentationViewport();
    const bool catalogOpenBeforeDistractionFree = workspace->isCatalogDrawerOpen();
    const bool adjustmentsOpenBeforeDistractionFree = workspace->isAdjustmentsDrawerOpen();
    distractionFreeAction->trigger();
    ASSERT_TRUE(waitForCondition([workspace, cropContextStrip, previewWidget] {
        return workspace->isDistractionFree() && cropContextStrip->isHidden() &&
               qFuzzyIsNull(previewWidget->presentationViewport().left()) &&
               qFuzzyIsNull(previewWidget->presentationViewport().top()) &&
               qFuzzyCompare(previewWidget->presentationViewport().right() + 1.0, qreal(previewWidget->width()) + 1.0);
    }));
    EXPECT_TRUE(cropAction->isChecked());
    EXPECT_TRUE(previewWidget->isCropEditing());
    EXPECT_EQ(applicationBarGeometry, window.menuBar()->geometry());
    distractionFreeAction->trigger();
    QElapsedTimer distractionFreeRestoreTimer;
    distractionFreeRestoreTimer.start();
    ASSERT_TRUE(waitForCondition(
        [workspace, cropContextStrip, previewWidget, viewportBeforeDistractionFree, &distractionFreeRestoreTimer] {
            return distractionFreeRestoreTimer.elapsed() >= 260 && !workspace->isDistractionFree() &&
                   !cropContextStrip->isHidden() &&
                   previewWidget->presentationViewport() == viewportBeforeDistractionFree;
        }));
    EXPECT_EQ(catalogOpenBeforeDistractionFree, workspace->isCatalogDrawerOpen());
    EXPECT_EQ(adjustmentsOpenBeforeDistractionFree, workspace->isAdjustmentsDrawerOpen());
    EXPECT_EQ(applicationBarGeometry, window.menuBar()->geometry());
    const QRectF cropViewport = previewWidget->presentationViewport();
    const qreal cropScale = std::min(cropViewport.width() / 2.0, cropViewport.height());
    const qreal cropLeft = cropViewport.left() + (cropViewport.width() - 2.0 * cropScale) / 2.0;
    const qreal cropTop = cropViewport.top() + (cropViewport.height() - cropScale) / 2.0;
    const QPoint cropStart(qRound(cropLeft + cropScale * 0.5), qRound(cropTop + cropScale * 0.5));
    const QPoint cropEnd(qRound(cropLeft + cropScale * 1.5), qRound(cropTop + cropScale * 0.5));
    sendMouseEvent(*previewWidget, QEvent::MouseButtonPress, cropStart, Qt::LeftButton, Qt::LeftButton);
    sendMouseEvent(*previewWidget, QEvent::MouseMove, cropEnd, Qt::NoButton, Qt::LeftButton);
    sendMouseEvent(*previewWidget, QEvent::MouseButtonRelease, cropEnd, Qt::LeftButton, Qt::NoButton);
    const core::types::NormalizedCrop firstDraft = previewWidget->cropDraft();
    const QPoint cropCenter = (cropStart + cropEnd) / 2;
    const QPoint movedCropCenter = cropCenter + QPoint(20, 0);
    sendMouseEvent(*previewWidget, QEvent::MouseButtonPress, cropCenter, Qt::LeftButton, Qt::LeftButton);
    sendMouseEvent(*previewWidget, QEvent::MouseMove, movedCropCenter, Qt::NoButton, Qt::LeftButton);
    sendMouseEvent(*previewWidget, QEvent::MouseButtonRelease, movedCropCenter, Qt::LeftButton, Qt::NoButton);
    const core::types::NormalizedCrop finalDraft = previewWidget->cropDraft();
    EXPECT_TRUE(core::types::isFullNormalizedCrop(catalogEditorFacade.editorSnapshot().params.crop));
    EXPECT_TRUE(cropAction->isChecked());
    EXPECT_TRUE(previewWidget->isCropEditing());
    EXPECT_NE(finalDraft, firstDraft);

    applyCropButton->click();
    ASSERT_TRUE(waitForCondition(
        [&catalogEditorFacade, finalDraft] { return catalogEditorFacade.editorSnapshot().params.crop == finalDraft; }));
    ASSERT_TRUE(waitForCondition(
        [cropAction, previewWidget] { return !cropAction->isChecked() && !previewWidget->isCropEditing(); }));
    ASSERT_TRUE(waitForCondition([previewWidget] { return previewWidget->isHardClippingOverlayVisible(); }));
    ASSERT_TRUE(waitForCondition([workspace] { return !workspace->isCropContextStripOpen(); }));
    EXPECT_EQ(applicationBarGeometry, window.menuBar()->geometry());
    const core::types::NormalizedCrop committedCrop = catalogEditorFacade.editorSnapshot().params.crop;
    const qreal normalizedMove = 20.0 / (2.0 * cropScale);
    EXPECT_NEAR(committedCrop.left, 0.25 + normalizedMove, 0.01);
    EXPECT_NEAR(committedCrop.right, 0.75 + normalizedMove, 0.01);

    ASSERT_TRUE(catalogEditorFacade.undoDevelop().hasValue());
    EXPECT_TRUE(core::types::isFullNormalizedCrop(catalogEditorFacade.editorSnapshot().params.crop));
    EXPECT_GT(catalogEditorFacade.editorSnapshot().params.exposureEv, 0.0F);
    ASSERT_TRUE(catalogEditorFacade.redoDevelop().hasValue());
    EXPECT_EQ(committedCrop, catalogEditorFacade.editorSnapshot().params.crop);

    ASSERT_TRUE(waitForCondition([rotateClockwiseAction] { return rotateClockwiseAction->isEnabled(); }));
    const core::types::NormalizedCrop clockwiseCrop =
        core::types::rotateNormalizedCrop(committedCrop, core::types::RightAngleRotation::Clockwise90);
    rotateClockwiseAction->trigger();
    ASSERT_TRUE(waitForCondition([&catalogEditorFacade, clockwiseCrop] {
        const core::client::EditorDevelopParams& params = catalogEditorFacade.editorSnapshot().params;
        return params.rightAngleRotation == core::types::RightAngleRotation::Clockwise90 &&
               params.crop == clockwiseCrop;
    }));
    ASSERT_TRUE(catalogEditorFacade.undoDevelop().hasValue());
    EXPECT_EQ(core::types::RightAngleRotation::None, catalogEditorFacade.editorSnapshot().params.rightAngleRotation);
    EXPECT_EQ(committedCrop, catalogEditorFacade.editorSnapshot().params.crop);
    ASSERT_TRUE(catalogEditorFacade.redoDevelop().hasValue());
    EXPECT_EQ(core::types::RightAngleRotation::Clockwise90,
              catalogEditorFacade.editorSnapshot().params.rightAngleRotation);
    EXPECT_EQ(clockwiseCrop, catalogEditorFacade.editorSnapshot().params.crop);

    ASSERT_TRUE(catalogEditorFacade.saveDevelopState().hasValue());
    ASSERT_TRUE(catalogEditorFacade
                    .activateSource({otherSourcePath.toUtf8().toStdString(),
                                     "jpg",
                                     "other.jpg",
                                     core::client::CatalogFileKind::RasterImage})
                    .hasValue());
    ASSERT_TRUE(waitForCondition([highlightClippingIndicator] {
        return highlightClippingIndicator->property("clippingState").toString() == QStringLiteral("near");
    }));
    EXPECT_NE(previewWidget->pixmap(Qt::ReturnByValue).toImage().pixelColor(sample), QColor(Qt::red));
    ASSERT_TRUE(catalogEditorFacade.selectPhoto({originalPhotoId}).hasValue());
    ASSERT_TRUE(waitForCondition([highlightClippingIndicator] {
        return highlightClippingIndicator->property("clippingState").toString() == QStringLiteral("hard");
    }));
    ASSERT_TRUE(waitForCondition([previewWidget, sample] {
        return previewWidget->pixmap(Qt::ReturnByValue).toImage().pixelColor(sample) == QColor(Qt::red);
    }));
    EXPECT_EQ(core::types::RightAngleRotation::Clockwise90,
              catalogEditorFacade.editorSnapshot().params.rightAngleRotation);
    EXPECT_EQ(clockwiseCrop, catalogEditorFacade.editorSnapshot().params.crop);

    ASSERT_TRUE(waitForCondition([rotateCounterclockwiseAction] { return rotateCounterclockwiseAction->isEnabled(); }));
    rotateCounterclockwiseAction->trigger();
    ASSERT_TRUE(waitForCondition([&catalogEditorFacade, committedCrop] {
        const core::client::EditorDevelopParams& params = catalogEditorFacade.editorSnapshot().params;
        return params.rightAngleRotation == core::types::RightAngleRotation::None && params.crop == committedCrop;
    }));
    for (int rotation = 0; rotation < 4; ++rotation)
    {
        rotateClockwiseAction->trigger();
    }
    ASSERT_TRUE(waitForCondition([&catalogEditorFacade, committedCrop] {
        const core::client::EditorDevelopParams& params = catalogEditorFacade.editorSnapshot().params;
        return params.rightAngleRotation == core::types::RightAngleRotation::None && params.crop == committedCrop;
    }));

    cropAction->trigger();
    ASSERT_TRUE(waitForCondition([previewWidget] { return previewWidget->isCropEditing(); }));
    resetCropAction->trigger();
    sendMouseEvent(*previewWidget, QEvent::MouseButtonPress, cropStart, Qt::LeftButton, Qt::LeftButton);
    sendMouseEvent(*previewWidget, QEvent::MouseMove, cropEnd, Qt::NoButton, Qt::LeftButton);
    sendMouseEvent(*previewWidget, QEvent::MouseButtonRelease, cropEnd, Qt::LeftButton, Qt::NoButton);
    EXPECT_NE(previewWidget->cropDraft(), committedCrop);
    QKeyEvent escape(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
    QApplication::sendEvent(previewWidget, &escape);
    ASSERT_TRUE(waitForCondition(
        [cropAction, previewWidget] { return !cropAction->isChecked() && !previewWidget->isCropEditing(); }));
    EXPECT_EQ(committedCrop, catalogEditorFacade.editorSnapshot().params.crop);

    cropAction->trigger();
    ASSERT_TRUE(waitForCondition([previewWidget] { return previewWidget->isCropEditing(); }));
    ASSERT_TRUE(waitForCondition([resetCropAction] { return resetCropAction->isEnabled(); }));
    resetCropAction->trigger();
    EXPECT_TRUE(core::types::isFullNormalizedCrop(previewWidget->cropDraft()));
    EXPECT_EQ(committedCrop, catalogEditorFacade.editorSnapshot().params.crop);
    cropAction->trigger();
    ASSERT_TRUE(waitForCondition([&catalogEditorFacade] {
        return core::types::isFullNormalizedCrop(catalogEditorFacade.editorSnapshot().params.crop);
    }));
    ASSERT_TRUE(catalogEditorFacade.undoDevelop().hasValue());
    EXPECT_EQ(committedCrop, catalogEditorFacade.editorSnapshot().params.crop);
    ASSERT_TRUE(catalogEditorFacade.redoDevelop().hasValue());
    EXPECT_TRUE(core::types::isFullNormalizedCrop(catalogEditorFacade.editorSnapshot().params.crop));

    cropAction->trigger();
    ASSERT_TRUE(waitForCondition([previewWidget] { return previewWidget->isCropEditing(); }));
    sendMouseEvent(*previewWidget, QEvent::MouseButtonPress, cropStart, Qt::LeftButton, Qt::LeftButton);
    sendMouseEvent(*previewWidget, QEvent::MouseMove, cropEnd, Qt::NoButton, Qt::LeftButton);
    sendMouseEvent(*previewWidget, QEvent::MouseButtonRelease, cropEnd, Qt::LeftButton, Qt::NoButton);
    const core::types::NormalizedCrop adjustmentDraft = previewWidget->cropDraft();
    const float exposureBeforeCropFinalization = catalogEditorFacade.editorSnapshot().params.exposureEv;
    const QPoint lowerExposurePosition(2, exposureSlider->height() / 2);
    const QPoint lowerExposureGlobalPosition = exposureSlider->mapToGlobal(lowerExposurePosition);
    QMouseEvent lowerExposurePress(QEvent::MouseButtonPress,
                                   QPointF(lowerExposurePosition),
                                   QPointF(lowerExposureGlobalPosition),
                                   Qt::LeftButton,
                                   Qt::LeftButton,
                                   Qt::NoModifier);
    QApplication::sendEvent(exposureSlider, &lowerExposurePress);
    QMouseEvent lowerExposureRelease(QEvent::MouseButtonRelease,
                                     QPointF(lowerExposurePosition),
                                     QPointF(lowerExposureGlobalPosition),
                                     Qt::LeftButton,
                                     Qt::NoButton,
                                     Qt::NoModifier);
    QApplication::sendEvent(exposureSlider, &lowerExposureRelease);
    ASSERT_TRUE(waitForCondition([&catalogEditorFacade, adjustmentDraft] {
        return catalogEditorFacade.editorSnapshot().params.crop == adjustmentDraft;
    }));
    EXPECT_NE(exposureBeforeCropFinalization, catalogEditorFacade.editorSnapshot().params.exposureEv);
    ASSERT_TRUE(catalogEditorFacade.undoDevelop().hasValue());
    EXPECT_EQ(adjustmentDraft, catalogEditorFacade.editorSnapshot().params.crop);
    EXPECT_FLOAT_EQ(exposureBeforeCropFinalization, catalogEditorFacade.editorSnapshot().params.exposureEv);
    ASSERT_TRUE(catalogEditorFacade.undoDevelop().hasValue());
    EXPECT_TRUE(core::types::isFullNormalizedCrop(catalogEditorFacade.editorSnapshot().params.crop));

    cropAction->trigger();
    ASSERT_TRUE(waitForCondition([previewWidget] { return previewWidget->isCropEditing(); }));
    sendMouseEvent(*previewWidget, QEvent::MouseButtonPress, cropStart, Qt::LeftButton, Qt::LeftButton);
    sendMouseEvent(*previewWidget, QEvent::MouseMove, cropEnd, Qt::NoButton, Qt::LeftButton);
    sendMouseEvent(*previewWidget, QEvent::MouseButtonRelease, cropEnd, Qt::LeftButton, Qt::NoButton);
    const core::types::NormalizedCrop enterDraft = previewWidget->cropDraft();
    QKeyEvent enter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
    QApplication::sendEvent(previewWidget, &enter);
    ASSERT_TRUE(waitForCondition(
        [&catalogEditorFacade, enterDraft] { return catalogEditorFacade.editorSnapshot().params.crop == enterDraft; }));
    ASSERT_TRUE(waitForCondition(
        [cropAction, previewWidget] { return !cropAction->isChecked() && !previewWidget->isCropEditing(); }));
    ASSERT_TRUE(catalogEditorFacade.undoDevelop().hasValue());
    EXPECT_TRUE(core::types::isFullNormalizedCrop(catalogEditorFacade.editorSnapshot().params.crop));

    cropAction->trigger();
    ASSERT_TRUE(waitForCondition([previewWidget] { return previewWidget->isCropEditing(); }));
    sendMouseEvent(*previewWidget, QEvent::MouseButtonPress, cropStart, Qt::LeftButton, Qt::LeftButton);
    sendMouseEvent(*previewWidget, QEvent::MouseMove, cropEnd, Qt::NoButton, Qt::LeftButton);
    sendMouseEvent(*previewWidget, QEvent::MouseButtonRelease, cropEnd, Qt::LeftButton, Qt::NoButton);
    const auto resizeDraft = previewWidget->cropDraft();
    bool resizePending = false;
    bool resizeReplaced = false;
    std::optional<core::client::PreviewRequestId> previousCropRequest;
    const auto resizeSubscription = catalogEditorFacade.subscribeToPreviewPresentation([&](const auto& event) {
        const auto& crop = event.snapshot.cropEditing;
        if (event.initial && crop.fullFrame)
        {
            previousCropRequest = crop.fullFrame->requestId;
        }
        resizePending = resizePending || (crop.enabled && !crop.fullFrame);
        resizeReplaced = resizeReplaced || (previousCropRequest && crop.fullFrame &&
                                            crop.fullFrame->requestId != previousCropRequest && !crop.activeRequestId);
    });
    ASSERT_TRUE(resizeSubscription.hasValue());
    ASSERT_TRUE(catalogEditorFacade.setPreviewViewport({{777, 555}}).hasValue());
    ASSERT_TRUE(waitForCondition(
        [&] { return resizePending && resizeReplaced && cropAction->isChecked() && previewWidget->isCropEditing(); }));
    resizeSubscription.value()->unsubscribe();
    EXPECT_EQ(resizeDraft, previewWidget->cropDraft());
    EXPECT_TRUE(core::types::isFullNormalizedCrop(catalogEditorFacade.editorSnapshot().params.crop));
    QKeyEvent resizeCancel(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
    QApplication::sendEvent(previewWidget, &resizeCancel);
    ASSERT_TRUE(waitForCondition(
        [cropAction, previewWidget] { return !cropAction->isChecked() && !previewWidget->isCropEditing(); }));

    cropAction->trigger();
    ASSERT_TRUE(waitForCondition([previewWidget] { return previewWidget->isCropEditing(); }));
    ASSERT_TRUE(catalogEditorFacade
                    .activateSource({otherSourcePath.toUtf8().toStdString(),
                                     "jpg",
                                     "other.jpg",
                                     core::client::CatalogFileKind::RasterImage})
                    .hasValue());
    ASSERT_TRUE(waitForCondition(
        [cropAction, previewWidget] { return !cropAction->isChecked() && !previewWidget->isCropEditing(); }));
}

struct CropRenderTarget
{
    std::mutex mutex;
    QSize value;
};

class CanonicalWindowPipeline final : public core::orchestration::IPreviewPipeline
{
public:
    // 목적: 실제 Tool render request의 target을 test-owned thread-safe 값에 기록
    // 입력: target: fixture와 renderer가 공유하는 observation
    // 출력: 동일한 기존 deterministic pipeline
    explicit CanonicalWindowPipeline(std::shared_ptr<CropRenderTarget> target) : m_target(std::move(target)) {}

    // 목적: RAW-shaped source proof와 odd proxy/native detail의 GUI 소비 검사
    // 입력: owner가 캡처한 request
    // 출력: RAW 화질을 대신하지 않는 deterministic metadata fixture
    core::orchestration::PreviewPipelineResult render(const core::orchestration::PreviewRequest& request,
                                                      core::orchestration::PreviewTier,
                                                      const core::types::CancellationToken&) override
    {
        if (request.role == core::client::PreviewFrameRole::EditableTool)
        {
            const std::scoped_lock lock(m_target->mutex);
            m_target->value = request.targetSize;
        }
        const auto full = core::geometry::resolveRightAngleOutputSize(701, 1001, request.params.rightAngleRotation);
        const auto plan =
            core::geometry::resolveGeometryPlan(full.value().width, full.value().height, request.params.crop, 0);
        auto region = plan.value().developRegion;
        const auto divisor = request.renderMode == core::orchestration::PreviewRenderMode::Interactive ? 31U : 13U;
        auto width = (region.width + divisor - 1) / divisor;
        auto height = (region.height + divisor - 1) / divisor;
        if (request.detailRegion)
        {
            region = {region.x + request.detailRegion->x,
                      region.y + request.detailRegion->y,
                      request.detailRegion->width,
                      request.detailRegion->height};
            width = region.width;
            height = region.height;
        }
        core::orchestration::PreviewPipelineFrame frame;
        frame.image = QImage(static_cast<int>(width), static_cast<int>(height), QImage::Format_RGBA8888);
        frame.image.fill(request.detailRegion                                           ? Qt::green
                         : request.role == core::client::PreviewFrameRole::EditableTool ? Qt::red
                                                                                        : Qt::blue);
        frame.sourceSize = QSize{static_cast<int>(plan.value().developRegion.width),
                                 static_cast<int>(plan.value().developRegion.height)};
        frame.editableSourceGeometry = core::orchestration::PreviewEditableSourceGeometry{
            {701, 1001}, 1, request.params.rightAngleRotation, full.value(), region};
        frame.sourceBinding = request.sourceReadContext ? request.sourceReadContext->binding : std::nullopt;
        const auto count = static_cast<std::size_t>(width) * height;
        std::vector<std::uint8_t> packed((count + 3) / 4, 0xaa);
        if (count % 4 != 0)
        {
            packed.back() &= static_cast<std::uint8_t>((1U << (2 * (count % 4))) - 1);
        }
        frame.hardClippingMap = {static_cast<int>(width),
                                 static_cast<int>(height),
                                 std::make_shared<const std::vector<std::uint8_t>>(std::move(packed))};
        return core::orchestration::PreviewPipelineResult::success(std::move(frame));
    }

private:
    std::shared_ptr<CropRenderTarget> m_target;
};

class ForwardingPreviewSource final : public core::client::IPreviewPresentationEventSource
{
public:
    // 목적: 같은 Facade authority의 public events를 보존하고 replay 회귀에 사용
    // 입력: source: window/subscription보다 오래 유지되는 caller-owned source
    // 출력: authority와 queue/lifetime 의미를 유지하는 forwarding source
    explicit ForwardingPreviewSource(core::client::IPreviewPresentationEventSource& source) : m_source(source) {}

    // 목적: 실제 subscription handle로 delivery와 unsubscribe를 위임
    // 입력: callback: window 또는 Activity consumer
    // 출력: 실제 authority의 RAII handle
    core::client::PreviewPresentationSubscriptionResult subscribeToPreviewPresentation(
        core::client::PreviewPresentationCallback callback) override
    {
        const auto result = m_source.subscribeToPreviewPresentation([this, callback](const auto& event) {
            events.push_back(event);
            callback(event);
            if (afterDelivery)
            {
                afterDelivery(event);
            }
        });
        if (result.hasValue())
        {
            callbacks.push_back({callback, result.value()});
        }
        return result;
    }

    // 목적: public consumer가 과거 immutable event를 다시 받아도 최신 view를 보존하는지 검사
    // 입력: event: 실제 authority에서 이미 받은 event의 복사본
    // 출력: 아직 active인 consumer에만 동일 event 전달
    void replay(const core::client::PreviewPresentationEvent& event)
    {
        for (const auto& entry : callbacks)
        {
            if (const auto handle = entry.second.lock(); handle && handle->isActive())
            {
                entry.first(event);
            }
        }
    }

    // 목적: window 종료 후 forwarding callback의 실제 unsubscribe 상태 확인
    // 입력: 없음
    // 출력: authority handle이 아직 active인 subscription 수
    std::size_t activeSubscriptions() const
    {
        return std::count_if(callbacks.begin(), callbacks.end(), [](const auto& entry) {
            const auto handle = entry.second.lock();
            return handle && handle->isActive();
        });
    }

    std::vector<core::client::PreviewPresentationEvent> events;
    core::client::PreviewPresentationCallback afterDelivery;

private:
    core::client::IPreviewPresentationEventSource& m_source;
    std::vector<std::pair<core::client::PreviewPresentationCallback,
                          std::weak_ptr<core::client::IPreviewPresentationSubscription>>>
        callbacks;
};

class CanonicalMainWindowTest : public ::testing::Test
{
protected:
    // 목적: 실제 Catalog/Editor/Adapter와 같은 authority의 forwarding source로 GUI 구성
    // 입력: 없음
    // 출력: metadata가 있는 portrait Final을 표시한 window
    void SetUp() override
    {
        ASSERT_TRUE(directory.isValid());
        const auto path = QDir(directory.path()).filePath(QStringLiteral("canonical.ARW"));
        QFile source(path);
        ASSERT_TRUE(source.open(QIODevice::WriteOnly));
        ASSERT_EQ(source.write("canonical-source"), 16);
        source.close();
        ASSERT_TRUE(catalog.openCatalog(QDir(directory.path()).filePath(QStringLiteral("canonical.db"))).hasValue());
        const auto registered = catalog.registerPhoto(
            {{path, QStringLiteral("arw"), QStringLiteral("canonical.ARW"), core::types::SupportedFileKind::Raw},
             core::types::FileScanStatus::Ready});
        ASSERT_TRUE(registered.hasValue());
        photoId = registered.value();
        ASSERT_TRUE(waitForCondition([&] {
            const auto photo = catalog.resolvePhoto(photoId);
            return photo.hasValue() && core::types::hasSourceContentHash(photo.value().photo.fingerprint);
        }));
        window = std::make_unique<MainWindow>(facade,
                                              ::flexraw::ui::test_support::emptyPresetClient(),
                                              exportAdapter,
                                              exportAdapter,
                                              exportDefaults,
                                              settings,
                                              profiles,
                                              CatalogStartupNotice{},
                                              nullptr,
                                              nullptr,
                                              nullptr,
                                              nullptr,
                                              facade::DisplayTargetResolver{},
                                              nullptr,
                                              &events);
        widget = window->findChild<editor::PreviewWidget*>();
        ASSERT_NE(widget, nullptr);
        window->show();
        QCoreApplication::processEvents();
        ASSERT_TRUE(owner.selectCatalogPhoto(photoId, widget->size()).hasValue());
        ASSERT_TRUE(waitForFinal());
    }

    // 목적: forwarding source와 Core owner보다 먼저 window/subscription 종료
    // 입력: 없음
    // 출력: queued callback 차단
    void TearDown() override
    {
        window.reset();
    }

    // 목적: 현재 sequence/content의 accepted Final이 GUI에 전달될 때까지 대기
    // 입력: 없음
    // 출력: 최신 Final과 종료 event가 있으면 true
    bool waitForFinal()
    {
        return waitForCondition([&] {
            if (events.events.empty())
                return false;
            const auto& snapshot = events.events.back().snapshot;
            return snapshot.currentFrame && snapshot.currentFrame->frameProjection &&
                   snapshot.currentFrame->tier == core::client::PreviewFrameTier::Standard &&
                   snapshot.currentFrame->mode == core::client::PreviewPresentationMode::Final &&
                   snapshot.currentFrame->previewSequence.value == owner.previewSequence() &&
                   snapshot.currentFrame->capturedContext->contentRevision == owner.editorSnapshot().contentRevision &&
                   !snapshot.activeRequestId && !widget->pixmap(Qt::ReturnByValue).isNull();
        });
    }

    // 목적: animation 없이 한 history step의 non-full/rotated Crop session 구성
    // 입력: 없음
    // 출력: 실제 owner의 Crop Final과 UI tool이 준비되면 true
    bool prepareResizeCrop()
    {
        auto* workspace = window->findChild<EdgeDrawerWorkspace*>(QStringLiteral("edgeDrawerWorkspace"));
        auto* crop = window->findChild<QAction*>(QStringLiteral("cropPreviewAction"));
        if (!workspace || !crop)
        {
            return false;
        }
        workspace->setReduceMotionAndEffects(true);
        widget->completePresentationTransition();
        auto params = owner.editorSnapshot().params;
        params.crop = {0.2, 0.2, 0.8, 0.8};
        params.rightAngleRotation = core::types::RightAngleRotation::Clockwise90;
        if (!owner.updateDevelopParams({params}).hasValue() || !waitForFinal())
        {
            return false;
        }
        crop->trigger();
        return waitForCropFinal();
    }

    // 목적: 이전 ID와 다른 현재 Crop Final이 실제 UI에 적용될 때까지 대기
    // 입력: previous: resize 전 parent ID 또는 최초 활성화의 0
    // 출력: current pixels와 accepted Final이 준비되면 true
    bool waitForCropFinal(core::client::PreviewRequestId previous = {})
    {
        return waitForCondition([&] {
            if (events.events.empty())
            {
                return false;
            }
            const auto& crop = events.events.back().snapshot.cropEditing;
            return crop.enabled && crop.fullFrame && crop.fullFrame->frameProjection &&
                   crop.fullFrame->tier == core::client::PreviewFrameTier::Standard && !crop.activeRequestId &&
                   crop.fullFrame->requestId != previous && widget->isCropEditing() &&
                   !widget->pixmap(Qt::ReturnByValue).isNull();
        });
    }

    // 목적: resize가 committed recipe나 aggregate history/persistence를 바꾸지 않았는지 검사
    // 입력: before: resize 전 Editor snapshot
    // 출력: processing projection의 새 frame ID와 별개인 state expectations
    void expectUnchangedRecipe(const core::client::EditorSnapshot& before)
    {
        const auto after = owner.editorSnapshot();
        EXPECT_EQ(after.params, before.params);
        EXPECT_EQ(after.sourceFixedLocalMasks, before.sourceFixedLocalMasks);
        EXPECT_EQ(after.contentRevision, before.contentRevision);
        EXPECT_EQ(after.persistedRevision, before.persistedRevision);
        EXPECT_EQ(after.dirty, before.dirty);
        EXPECT_EQ(after.canUndo, before.canUndo);
        EXPECT_EQ(after.canRedo, before.canRedo);
        EXPECT_EQ(after.anyEditActive, before.anyEditActive);
        EXPECT_EQ(after.persistenceState, before.persistenceState);
        EXPECT_FALSE(owner.previewEditableSourceState().enabled);
    }

    // 목적: 실제 Tool render에 캡처된 새 target을 thread-safe하게 조회
    // 입력: 없음
    // 출력: 마지막 EditableTool request의 target
    QSize renderedCropTarget()
    {
        const std::scoped_lock lock(cropRenderTarget->mutex);
        return cropRenderTarget->value;
    }

    // 목적: resize 전 단일 편집만 undo/redo되는 실제 history 의미 검사
    // 입력: initial: 최초 params, committed: resize 전 committed snapshot
    // 출력: explicit tool 종료와 one-step undo/redo expectations
    void expectSingleHistoryStep(const core::client::EditorSnapshot& initial,
                                 const core::client::EditorSnapshot& committed)
    {
        QKeyEvent cancel(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
        QApplication::sendEvent(widget, &cancel);
        ASSERT_TRUE(waitForCondition([&] { return !widget->isCropEditing(); }));
        const auto undone = owner.undoDevelop();
        ASSERT_TRUE(undone.hasValue());
        EXPECT_EQ(undone.value().params, initial.params);
        EXPECT_EQ(undone.value().canUndo, initial.canUndo);
        const auto redone = owner.redoDevelop();
        ASSERT_TRUE(redone.hasValue());
        EXPECT_EQ(redone.value().params, committed.params);
        EXPECT_EQ(redone.value().canRedo, committed.canRedo);
    }

    QTemporaryDir directory;
    std::shared_ptr<CropRenderTarget> cropRenderTarget{std::make_shared<CropRenderTarget>()};
    core::orchestration::PreviewOrchestrator preview{std::make_unique<CanonicalWindowPipeline>(cropRenderTarget)};
    core::orchestration::CatalogOrchestrator catalog;
    core::orchestration::CatalogThumbnailOrchestrator thumbnails{
        std::make_unique<core::orchestration::FileCatalogThumbnailPipeline>()};
    core::orchestration::EditorOrchestrator owner{preview, catalog};
    core::orchestration::CatalogSessionOrchestrator session{catalog, owner};
    core::orchestration::QtSourceResolutionEventSource resolution{catalog};
    facade::CatalogEditorFacade facade{catalog, session, thumbnails, owner, resolution};
    ForwardingPreviewSource events{facade};
    core::orchestration::ExportOrchestrator exporter{
        std::make_unique<core::orchestration::FileExportPipeline>(::flexraw::test::testPathIdentityService())};
    QSettings settings{QDir(directory.path()).filePath(QStringLiteral("ui.ini")), QSettings::IniFormat};
    settings::QtWorkerProfileSettingsAdapter profiles{settings};
    settings::QtExportSettingsAdapter exportDefaults{settings};
    export_::QtExportClientAdapter exportAdapter{exporter, profiles};
    core::types::PhotoId photoId;
    editor::PreviewWidget* widget{nullptr};
    std::unique_ptr<MainWindow> window;
};

struct CropPendingUi
{
    core::client::PreviewPresentationEventSequence sequence;
    bool independentEnabled{false};
    bool cropActive{false};
    bool actionChecked{false};
    bool sourceActionEnabled{false};
    bool applyEnabled{false};
    bool contextStripOpen{false};
    bool pixelsVisible{false};
    bool hasDetail{false};
    bool sourceProjection{false};
    bool fit{true};
    core::types::NormalizedCrop draft;
    qreal scale{0};
    QPointF pan;
};

// 목적: immutable pending event를 소비한 직후의 실제 UI 상태 기록
// 입력: source: 같은 authority의 forwarding source, window/widget: 실제 consumer
// 출력: 같은 event의 마지막 consumer delivery 후 상태를 보관하는 observation
std::shared_ptr<std::vector<CropPendingUi>> observeCropPending(ForwardingPreviewSource& source,
                                                               MainWindow& window,
                                                               editor::PreviewWidget& widget)
{
    auto samples = std::make_shared<std::vector<CropPendingUi>>();
    source.afterDelivery = [samples, &window, &widget](const auto& event) {
        if (!event.snapshot.cropEditing.enabled || event.snapshot.cropEditing.fullFrame)
        {
            return;
        }
        auto* action = window.findChild<QAction*>(QStringLiteral("cropPreviewAction"));
        auto* pixels = window.findChild<QAction*>(QStringLiteral("previewPixelsAction"));
        auto* apply = window.findChild<QToolButton*>(QStringLiteral("applyCropButton"));
        auto* workspace = window.findChild<EdgeDrawerWorkspace*>(QStringLiteral("edgeDrawerWorkspace"));
        const CropPendingUi current{event.sequence,
                                    event.snapshot.editableSource.enabled,
                                    widget.isCropEditing(),
                                    action && action->isChecked(),
                                    pixels && pixels->isEnabled(),
                                    apply && apply->isEnabled(),
                                    workspace && workspace->isCropContextStripOpen(),
                                    !widget.pixmap(Qt::ReturnByValue).isNull(),
                                    widget.hasSourceDetailPreview(),
                                    widget.isSourcePixelProjectionActive(),
                                    widget.isFitToWindow(),
                                    widget.cropDraft(),
                                    widget.presentationScale(),
                                    widget.presentationImageRect().center() - widget.presentationViewport().center()};
        if (!samples->empty() && samples->back().sequence == event.sequence)
        {
            samples->back() = current;
        }
        else
        {
            samples->push_back(current);
        }
    };
    return samples;
}

TEST_F(CanonicalMainWindowTest, WindowResizePreservesCropManualPanAndActivePointerDraft)
{
    const auto initial = owner.editorSnapshot();
    ASSERT_TRUE(prepareResizeCrop());
    const auto committed = owner.editorSnapshot();
    const auto oldParent = owner.previewExactDetailParent(core::client::PreviewFrameRole::EditableTool);
    ASSERT_TRUE(oldParent);
    ::testing::Test::RecordProperty("devicePixelRatio", QString::number(widget->devicePixelRatioF()).toStdString());
    widget->zoomIn();
    widget->zoomIn();
    const auto center = widget->presentationViewport().center().toPoint();
    sendMouseEvent(*widget, QEvent::MouseButtonPress, center, Qt::RightButton, Qt::RightButton);
    sendMouseEvent(*widget, QEvent::MouseMove, center + QPoint(20, 12), Qt::NoButton, Qt::RightButton);
    sendMouseEvent(*widget, QEvent::MouseButtonRelease, center + QPoint(20, 12), Qt::RightButton, Qt::NoButton);
    const auto target = widget->presentationImageRect();
    const auto startDraft = widget->cropDraft();
    const auto anchor = target.center().toPoint();
    const QPointF anchorNormalized((anchor.x() - target.left()) / target.width(),
                                   (anchor.y() - target.top()) / target.height());
    sendMouseEvent(*widget, QEvent::MouseButtonPress, anchor, Qt::LeftButton, Qt::LeftButton);
    sendMouseEvent(*widget, QEvent::MouseMove, anchor + QPoint(15, 12), Qt::NoButton, Qt::LeftButton);
    const auto draft = widget->cropDraft();
    ASSERT_NE(draft, startDraft);
    const auto scale = widget->presentationScale();
    const auto pan = target.center() - widget->presentationViewport().center();
    const auto oldSize = widget->size();
    const auto pending = observeCropPending(events, *window, *widget);
    window->resize(window->size() + QSize(80, 60));
    ASSERT_TRUE(waitForCondition([&] { return widget->size() != oldSize; }));
    ASSERT_TRUE(waitForCropFinal(oldParent->context.requestId));
    ASSERT_FALSE(pending->empty());
    for (const auto& state : *pending)
    {
        EXPECT_FALSE(state.independentEnabled);
        EXPECT_TRUE(state.cropActive);
        EXPECT_TRUE(state.actionChecked);
        EXPECT_FALSE(state.sourceActionEnabled);
        EXPECT_FALSE(state.applyEnabled);
        EXPECT_TRUE(state.contextStripOpen);
        EXPECT_FALSE(state.pixelsVisible);
        EXPECT_FALSE(state.hasDetail);
        EXPECT_FALSE(state.sourceProjection);
        EXPECT_FALSE(state.fit);
        EXPECT_EQ(state.draft, draft);
        EXPECT_NEAR(state.scale, scale, 1e-9);
        EXPECT_NEAR(state.pan.x(), pan.x(), 0.001);
        EXPECT_NEAR(state.pan.y(), pan.y(), 0.001);
    }
    const auto parent = owner.previewExactDetailParent(core::client::PreviewFrameRole::EditableTool);
    ASSERT_TRUE(parent);
    EXPECT_EQ(parent->projection, oldParent->projection);
    EXPECT_NE(parent->context.requestId, oldParent->context.requestId);
    EXPECT_EQ(renderedCropTarget(), widget->size());
    EXPECT_EQ(owner.previewTargetSize(), widget->size());
    EXPECT_EQ(widget->cropDraft(), draft);
    EXPECT_NEAR(widget->presentationScale(), scale, 1e-9);
    const auto movedTarget = widget->presentationImageRect();
    const auto next =
        QPointF(movedTarget.left() + movedTarget.width() * 0.54, movedTarget.top() + movedTarget.height() * 0.53)
            .toPoint();
    sendMouseEvent(*widget, QEvent::MouseMove, next, Qt::NoButton, Qt::LeftButton);
    sendMouseEvent(*widget, QEvent::MouseButtonRelease, next, Qt::LeftButton, Qt::NoButton);
    EXPECT_NEAR(widget->cropDraft().left, startDraft.left + 0.54 - anchorNormalized.x(), 0.002);
    EXPECT_NEAR(widget->cropDraft().top, startDraft.top + 0.53 - anchorNormalized.y(), 0.002);
    expectUnchangedRecipe(committed);
    events.afterDelivery = {};
    expectSingleHistoryStep(initial, committed);
}

TEST_F(CanonicalMainWindowTest, WindowResizeReparentsCropPhysicalDetailAndRejectsOldResultReplay)
{
    const auto initial = owner.editorSnapshot();
    ASSERT_TRUE(prepareResizeCrop());
    const auto committed = owner.editorSnapshot();
    const auto oldParent = owner.previewExactDetailParent(core::client::PreviewFrameRole::EditableTool);
    ASSERT_TRUE(oldParent);
    ::testing::Test::RecordProperty("devicePixelRatio", QString::number(widget->devicePixelRatioF()).toStdString());
    widget->showSourcePixelsAt100Percent();
    ASSERT_TRUE(waitForCondition([&] { return widget->hasSourceDetailPreview(); }));
    const auto oldEvent = events.events.back();
    ASSERT_TRUE(oldEvent.snapshot.detail.frame);
    const auto oldChild = *oldEvent.snapshot.detail.frame;
    const auto draft = widget->cropDraft();
    const auto scale = widget->presentationScale();
    const auto oldSize = widget->size();
    const auto pending = observeCropPending(events, *window, *widget);
    window->resize(window->size() + QSize(80, 60));
    ASSERT_TRUE(waitForCondition([&] { return widget->size() != oldSize; }));
    ASSERT_TRUE(waitForCropFinal(oldParent->context.requestId));
    ASSERT_TRUE(waitForCondition([&] { return widget->hasSourceDetailPreview(); }));
    ASSERT_FALSE(pending->empty());
    for (const auto& state : *pending)
    {
        EXPECT_FALSE(state.independentEnabled);
        EXPECT_TRUE(state.cropActive);
        EXPECT_TRUE(state.actionChecked);
        EXPECT_FALSE(state.sourceActionEnabled);
        EXPECT_FALSE(state.applyEnabled);
        EXPECT_TRUE(state.contextStripOpen);
        EXPECT_TRUE(state.sourceProjection);
        EXPECT_FALSE(state.fit);
        EXPECT_FALSE(state.pixelsVisible);
        EXPECT_FALSE(state.hasDetail);
        EXPECT_EQ(state.draft, draft);
        EXPECT_NEAR(state.scale, scale, 1e-9);
    }
    const auto parent = owner.previewExactDetailParent(core::client::PreviewFrameRole::EditableTool);
    ASSERT_TRUE(parent);
    EXPECT_NE(parent->context.requestId, oldParent->context.requestId);
    EXPECT_EQ(parent->projection, oldParent->projection);
    EXPECT_EQ(owner.previewDetailState().exactParent, parent);
    EXPECT_EQ(renderedCropTarget(), widget->size());
    EXPECT_EQ(owner.previewTargetSize(), widget->size());
    EXPECT_TRUE(widget->isSourcePixelProjectionActive());
    EXPECT_NEAR(widget->presentationScale(), 1.0 / widget->devicePixelRatioF(), 1e-9);
    const auto currentEvent = events.events.back();
    ASSERT_TRUE(currentEvent.snapshot.detail.frame);
    const auto& child = *currentEvent.snapshot.detail.frame;
    EXPECT_EQ(child.exactParent, parent);
    ASSERT_TRUE(child.frameProjection);
    EXPECT_EQ(child.frameProjection->canonicalRegion,
              core::types::PixelRect({parent->projection.canonicalRegion.x + child.region.x,
                                      parent->projection.canonicalRegion.y + child.region.y,
                                      child.region.width,
                                      child.region.height}));
    const auto image = widget->pixmap(Qt::ReturnByValue).toImage();
    const auto camera = widget->presentationImageRect();
    const auto sample = (camera.center() * widget->devicePixelRatioF()).toPoint();
    EXPECT_EQ(image.pixelColor(sample), QColor(Qt::green));
    events.replay(oldEvent);
    auto terminal = oldEvent;
    const auto context = *oldChild.capturedContext;
    terminal.detail = core::client::PreviewDetailTransition{
        false,
        false,
        std::nullopt,
        core::client::PreviewTerminal{
            context.requestId,
            context.photoId,
            context.contentRevision.develop,
            context.previewSequence,
            core::client::PreviewTerminalState::Failed,
            core::client::ClientError{core::client::ClientErrorCode::Unknown, "Old resize detail."},
            context}};
    events.replay(terminal);
    EXPECT_EQ(widget->pixmap(Qt::ReturnByValue).toImage(), image);
    EXPECT_EQ(widget->presentationImageRect(), camera);
    EXPECT_TRUE(widget->hasSourceDetailPreview());
    EXPECT_EQ(owner.previewDetailState().exactParent, parent);
    EXPECT_TRUE(owner.setPreviewDetail({true, oldParent->context.requestId, oldChild.region, oldParent}).hasError());
    EXPECT_EQ(owner.previewDetailState().exactParent, parent);
    expectUnchangedRecipe(committed);
    events.afterDelivery = {};
    expectSingleHistoryStep(initial, committed);
}

TEST_F(CanonicalMainWindowTest, NormalCropOriginAndToolDetailUseTheirOwnAcceptedParent)
{
    auto params = owner.editorSnapshot().params;
    params.crop = {0.1, 0.2, 0.8, 0.9};
    params.rightAngleRotation = core::types::RightAngleRotation::Clockwise90;
    ASSERT_TRUE(owner.updateDevelopParams({params}).hasValue());
    ASSERT_TRUE(waitForFinal());
    const auto normal = *owner.previewExactDetailParent(core::client::PreviewFrameRole::Normal);
    const auto target = widget->presentationImageRect();
    EXPECT_NEAR(target.width() / target.height(),
                double(normal.projection.canonicalRegion.width) / normal.projection.canonicalRegion.height,
                1e-9);
    auto* pixels = window->findChild<QAction*>(QStringLiteral("previewPixelsAction"));
    ASSERT_NE(pixels, nullptr);
    pixels->trigger();
    ASSERT_TRUE(waitForCondition([&] { return widget->hasSourceDetailPreview(); }));
    EXPECT_EQ(owner.previewDetailState().exactParent, normal);
    auto* crop = window->findChild<QAction*>(QStringLiteral("cropPreviewAction"));
    ASSERT_NE(crop, nullptr);
    crop->trigger();
    ASSERT_TRUE(waitForCondition([&] {
        return widget->isCropEditing() && owner.previewExactDetailParent(core::client::PreviewFrameRole::EditableTool);
    }));
    pixels->trigger();
    ASSERT_TRUE(waitForCondition(
        [&] { return widget->hasSourceDetailPreview() && owner.previewDetailState().exactParent != normal; }));
    const auto tool = *owner.previewDetailState().exactParent;
    EXPECT_FALSE(widget->isHardClippingOverlayVisible());
    EXPECT_EQ(tool.context.role, core::client::PreviewFrameRole::EditableTool);
    EXPECT_EQ(tool.projection.canonicalRegion.x, 0U);
    EXPECT_EQ(tool.projection.canonicalRegion.width, tool.projection.canonicalFullGeometry.width);
    EXPECT_NE(tool.context.requestId, normal.context.requestId);
}

TEST_F(CanonicalMainWindowTest, PhysicalCameraSurvivesInteractiveFinalPendingAndStaleEventReplay)
{
    auto* clipping = window->findChild<QAction*>(QStringLiteral("hardClippingOverlayAction"));
    ASSERT_NE(clipping, nullptr);
    clipping->setChecked(true);
    EXPECT_TRUE(widget->isHardClippingOverlayVisible());
    widget->showSourcePixelsAt100Percent();
    ASSERT_TRUE(waitForCondition([&] { return widget->hasSourceDetailPreview(); }));
    const auto old = events.events.back();
    const auto camera = widget->presentationImageRect();
    const auto scale = widget->presentationScale();
    owner.beginEdit();
    auto params = owner.editorSnapshot().params;
    params.exposureEv = 0.7F;
    ASSERT_TRUE(owner.updateDevelopParams({params}).hasValue());
    ASSERT_TRUE(waitForCondition([&] {
        return !events.events.empty() && events.events.back().snapshot.currentFrame &&
               events.events.back().snapshot.currentFrame->mode == core::client::PreviewPresentationMode::Interactive;
    }));
    EXPECT_TRUE(widget->isSourcePixelProjectionActive());
    EXPECT_DOUBLE_EQ(widget->presentationScale(), scale);
    EXPECT_EQ(widget->presentationImageRect(), camera);
    EXPECT_FALSE(widget->hasSourceDetailPreview());
    EXPECT_FALSE(widget->hasHardClippingOverlay());
    owner.endEdit();
    ASSERT_TRUE(waitForFinal());
    ASSERT_TRUE(waitForCondition([&] { return widget->hasSourceDetailPreview(); }));
    const auto parent = owner.previewDetailState().exactParent;
    EXPECT_TRUE(widget->isHardClippingOverlayVisible());
    EXPECT_NE(parent->context.requestId, old.snapshot.currentFrame->requestId);
    events.replay(old);
    auto failed = old;
    const auto context = *old.snapshot.currentFrame->capturedContext;
    failed.terminal =
        core::client::PreviewTerminal{context.requestId,
                                      context.photoId,
                                      context.contentRevision.develop,
                                      context.previewSequence,
                                      core::client::PreviewTerminalState::Failed,
                                      core::client::ClientError{core::client::ClientErrorCode::Unknown, "Old failure."},
                                      context};
    events.replay(failed);
    EXPECT_TRUE(widget->hasSourceDetailPreview());
    EXPECT_EQ(owner.previewDetailState().exactParent, parent);
    EXPECT_EQ(widget->presentationImageRect(), camera);
    EXPECT_DOUBLE_EQ(widget->presentationScale(), scale);
}

TEST_F(CanonicalMainWindowTest, SamePhotoSourceTokenReplayCannotReplaceCurrentParentOrCamera)
{
    const auto old = events.events.back();
    owner.clearSelection();
    ASSERT_TRUE(owner.selectCatalogPhoto(photoId, widget->size()).hasValue());
    ASSERT_TRUE(waitForFinal());
    EXPECT_NE(events.events.back().snapshot.sourceBindingToken, old.snapshot.sourceBindingToken);
    widget->showSourcePixelsAt100Percent();
    ASSERT_TRUE(waitForCondition([&] { return widget->hasSourceDetailPreview(); }));
    const auto parent = owner.previewDetailState().exactParent;
    const auto camera = widget->presentationImageRect();
    auto replay = old;
    replay.frameUpdated = true;
    events.replay(replay);
    EXPECT_EQ(owner.previewDetailState().exactParent, parent);
    EXPECT_EQ(widget->presentationImageRect(), camera);
    EXPECT_TRUE(widget->hasSourceDetailPreview());
    window.reset();
    EXPECT_EQ(events.activeSubscriptions(), 0U);
    events.replay(replay);
}

TEST_F(CanonicalMainWindowTest, InvalidPresentIsHiddenAndAbsentMetadataKeepsLegacyFinalSupport)
{
    auto event = events.events.back();
    ASSERT_TRUE(event.snapshot.currentFrame);
    ASSERT_TRUE(event.snapshot.currentFrame->frameProjection);
    event.frameUpdated = true;
    ++event.sequence.value;
    event.snapshot.currentFrame->frameProjection->projectionId = 0;
    events.replay(event);
    EXPECT_TRUE(widget->pixmap(Qt::ReturnByValue).isNull());
    EXPECT_FALSE(widget->hasHardClippingOverlay());
    ++event.sequence.value;
    event.snapshot.currentFrame->frameProjection.reset();
    events.replay(event);
    EXPECT_FALSE(widget->pixmap(Qt::ReturnByValue).isNull());
    auto* pixels = window->findChild<QAction*>(QStringLiteral("previewPixelsAction"));
    ASSERT_NE(pixels, nullptr);
    EXPECT_TRUE(pixels->isEnabled());
}

TEST_F(CanonicalMainWindowTest, RejectsMalformedExactChildWithoutReplacingLastNativePixels)
{
    widget->showSourcePixelsAt100Percent();
    ASSERT_TRUE(waitForCondition([&] { return widget->hasSourceDetailPreview(); }));
    auto event = events.events.back();
    ASSERT_TRUE(event.snapshot.detail.frame);
    const auto valid = *event.snapshot.detail.frame;
    QImage red(static_cast<int>(valid.region.width), static_cast<int>(valid.region.height), QImage::Format_RGB32);
    red.fill(Qt::red);
    const auto badPixels = facade::toDisplayFrame(red, valid.frame.previewRevision());
    ASSERT_TRUE(badPixels);
    const auto center = (QPointF(widget->rect().center()) * widget->devicePixelRatioF()).toPoint();
    for (int variant = 0; variant < 5; ++variant)
    {
        ++event.sequence.value;
        event.frameUpdated = false;
        event.detail = core::client::PreviewDetailTransition{false, true, std::nullopt, std::nullopt};
        event.snapshot.detail.frame = valid;
        auto& child = *event.snapshot.detail.frame;
        child.frame = *badPixels;
        if (variant == 0)
            child.capturedContext.reset();
        if (variant == 1)
            child.capturedContext->role = core::client::PreviewFrameRole::Normal;
        if (variant == 2)
            ++child.capturedContext->requestId.value;
        if (variant == 3)
            ++child.capturedContext->previewSequence.value;
        if (variant == 4)
        {
            child.requestId = child.exactParent->context.requestId;
            child.capturedContext->requestId = child.requestId;
        }
        events.replay(event);
        EXPECT_TRUE(widget->hasSourceDetailPreview());
        EXPECT_EQ(widget->pixmap(Qt::ReturnByValue).toImage().pixelColor(center), QColor(Qt::green));
    }
}

TEST_F(CanonicalMainWindowTest, BeforePresentProjectionRequiresItsOwnCapturedContext)
{
    auto* before = window->findChild<QAction*>(QStringLiteral("beforePreviewAction"));
    ASSERT_NE(before, nullptr);
    before->trigger();
    ASSERT_TRUE(waitForCondition(
        [&] { return !events.events.empty() && events.events.back().snapshot.comparison.baselineFrame; }));
    auto event = events.events.back();
    const auto valid = *event.snapshot.comparison.baselineFrame;
    ASSERT_TRUE(valid.frameProjection);
    QImage red(static_cast<int>(valid.frame.width()), static_cast<int>(valid.frame.height()), QImage::Format_RGB32);
    red.fill(Qt::red);
    const auto redFrame = facade::toDisplayFrame(red, valid.frame.previewRevision());
    ASSERT_TRUE(redFrame);
    const auto center = (QPointF(widget->rect().center()) * widget->devicePixelRatioF()).toPoint();
    for (int variant = 0; variant < 3; ++variant)
    {
        ++event.sequence.value;
        event.frameUpdated = false;
        event.comparison = core::client::PreviewComparisonTransition{false, true, std::nullopt, std::nullopt};
        event.snapshot.comparison.baselineFrame = valid;
        auto& baseline = *event.snapshot.comparison.baselineFrame;
        baseline.frame = *redFrame;
        if (variant == 0)
            baseline.capturedContext.reset();
        if (variant == 1)
            baseline.capturedContext->role = core::client::PreviewFrameRole::Normal;
        if (variant == 2)
            ++baseline.capturedContext->requestId.value;
        events.replay(event);
        EXPECT_NE(widget->pixmap(Qt::ReturnByValue).toImage().pixelColor(center), QColor(Qt::red));
    }
    ++event.sequence.value;
    event.snapshot.comparison.baselineFrame = valid;
    event.snapshot.comparison.baselineFrame->frame = *redFrame;
    events.replay(event);
    EXPECT_EQ(widget->pixmap(Qt::ReturnByValue).toImage().pixelColor(center), QColor(Qt::red));
}

}  // namespace
}  // namespace flexraw::ui::mainwindow
