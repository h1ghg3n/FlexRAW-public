#include <QApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QImage>
#include <QKeyEvent>
#include <QLineEdit>
#include <QMouseEvent>
#include <QScrollArea>
#include <QScrollBar>
#include <QSlider>
#include <QSplitter>
#include <QThread>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWidget>

#include <gtest/gtest.h>

#include "edge_drawer_workspace.h"
#include "preview_widget.h"

namespace flexraw::ui::mainwindow
{
namespace
{

// 목적: QtTest dependency 없이 drawer 또는 Preview widget에 pointer event 전달
// 입력: widget: 대상, type/position/button/buttons: pointer event 정보
// 출력: synchronous event handler 실행
void sendMouseEvent(
    QWidget& widget, QEvent::Type type, const QPoint& position, Qt::MouseButton button, Qt::MouseButtons buttons)
{
    QMouseEvent event(type, QPointF(position), QPointF(widget.mapToGlobal(position)), button, buttons, Qt::NoModifier);
    QApplication::sendEvent(&widget, &event);
}

// 목적: drag 중 이동하는 drawer handle에 고정된 global pointer event 전달
// 입력: widget: 대상, type/globalPosition/button/buttons: pointer event 정보
// 출력: widget 이동과 무관한 synchronous event handler 실행
void sendGlobalMouseEvent(
    QWidget& widget, QEvent::Type type, const QPoint& globalPosition, Qt::MouseButton button, Qt::MouseButtons buttons)
{
    const QPoint localPosition = widget.mapFromGlobal(globalPosition);
    QMouseEvent event(type, QPointF(localPosition), QPointF(globalPosition), button, buttons, Qt::NoModifier);
    QApplication::sendEvent(&widget, &event);
}

// 목적: animation timer가 terminal event를 발행할 때까지 bounded event loop 진행
// 입력: milliseconds: 최대 대기 시간
// 출력: 지정 시간 동안 queued Qt event 처리
void processEventsFor(int milliseconds)
{
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < milliseconds)
    {
        QApplication::processEvents(QEventLoop::AllEvents, 5);
        QThread::msleep(1);
    }
}

TEST(EdgeDrawerWorkspaceTest, PreservesDockedFallbackAndRevealsPreviewBehindCatalogDrawer)
{
    auto* catalog = new QWidget();
    auto* editor = new QWidget();
    auto* adjustments = new QWidget();
    EdgeDrawerWorkspace workspace(catalog, editor, adjustments, settings::WorkspaceLayoutMode::Docked);
    workspace.resize(1000, 600);
    workspace.show();
    QApplication::processEvents();

    QSplitter* splitter = workspace.findChild<QSplitter*>(QStringLiteral("workspaceSplitter"));
    QToolButton* catalogToggle = workspace.findChild<QToolButton*>(QStringLiteral("catalogDrawerToggleButton"));
    QToolButton* adjustmentsToggle = workspace.findChild<QToolButton*>(QStringLiteral("adjustmentsDrawerToggleButton"));
    ASSERT_NE(nullptr, splitter);
    ASSERT_NE(nullptr, catalogToggle);
    ASSERT_NE(nullptr, adjustmentsToggle);
    EXPECT_EQ(Qt::TabFocus, catalogToggle->focusPolicy());
    EXPECT_EQ(Qt::TabFocus, adjustmentsToggle->focusPolicy());
    EXPECT_TRUE(splitter->isVisible());
    EXPECT_FALSE(catalogToggle->isVisible());
    EXPECT_FALSE(adjustmentsToggle->isVisible());
    EXPECT_EQ(3, splitter->count());
    EXPECT_FALSE(catalog->autoFillBackground());

    workspace.setReduceMotionAndEffects(true);
    workspace.setLayoutMode(settings::WorkspaceLayoutMode::EdgeDrawer);
    QApplication::processEvents();
    QWidget* drawerPage = workspace.findChild<QWidget*>(QStringLiteral("edgeDrawerPage"));
    ASSERT_NE(nullptr, drawerPage);
    EXPECT_TRUE(drawerPage->isVisible());
    EXPECT_TRUE(catalogToggle->isVisible());
    EXPECT_TRUE(adjustmentsToggle->isVisible());
    EXPECT_TRUE(catalog->autoFillBackground());
    EXPECT_EQ(drawerPage->rect(), editor->geometry());
    EXPECT_EQ(0, catalog->geometry().top());

    catalogToggle->click();
    QApplication::processEvents();
    EXPECT_FALSE(workspace.isCatalogDrawerOpen());
    EXPECT_TRUE(catalog->isHidden());
    EXPECT_EQ(drawerPage->rect(), editor->geometry());
    EXPECT_EQ((catalog->width() - catalogToggle->width()) / 2, catalogToggle->geometry().left());
    EXPECT_LT(catalogToggle->geometry().top(), 40);

    adjustmentsToggle->click();
    QApplication::processEvents();
    EXPECT_FALSE(workspace.isAdjustmentsDrawerOpen());
    EXPECT_TRUE(adjustments->isHidden());
    EXPECT_EQ(drawerPage->width() - adjustments->width() + (adjustments->width() - adjustmentsToggle->width()) / 2,
              adjustmentsToggle->geometry().left());
    EXPECT_LT(adjustmentsToggle->geometry().right(), drawerPage->width() - 40);
    EXPECT_LT(adjustmentsToggle->geometry().bottom(), drawerPage->height());
    EXPECT_GT(adjustmentsToggle->geometry().bottom(), drawerPage->height() - 40);

    workspace.setLayoutMode(settings::WorkspaceLayoutMode::Docked);
    QApplication::processEvents();
    EXPECT_TRUE(splitter->isVisible());
    EXPECT_FALSE(catalogToggle->isVisible());
    EXPECT_FALSE(adjustmentsToggle->isVisible());
    EXPECT_EQ(3, splitter->count());
    EXPECT_FALSE(catalog->autoFillBackground());
}

TEST(EdgeDrawerWorkspaceTest, RevealsPullTabsForEdgeHoverAndKeyboardFocus)
{
    auto* catalog = new QWidget();
    auto* editor = new QWidget();
    auto* adjustments = new QWidget();
    editor->setFocusPolicy(Qt::StrongFocus);
    EdgeDrawerWorkspace workspace(catalog, editor, adjustments, settings::WorkspaceLayoutMode::EdgeDrawer);
    workspace.setReduceMotionAndEffects(true);
    workspace.resize(1000, 600);
    workspace.show();
    editor->setFocus();
    QApplication::processEvents();

    auto* catalogToggle = workspace.findChild<QToolButton*>(QStringLiteral("catalogDrawerToggleButton"));
    auto* adjustmentsToggle = workspace.findChild<QToolButton*>(QStringLiteral("adjustmentsDrawerToggleButton"));
    ASSERT_NE(nullptr, catalogToggle);
    ASSERT_NE(nullptr, adjustmentsToggle);
    EXPECT_TRUE(catalogToggle->text().isEmpty());
    EXPECT_TRUE(adjustmentsToggle->text().isEmpty());
    EXPECT_FALSE(catalogToggle->mask().isEmpty());
    EXPECT_FALSE(adjustmentsToggle->mask().isEmpty());
    EXPECT_TRUE(catalogToggle->mask().contains(catalogToggle->rect().center()));
    EXPECT_TRUE(adjustmentsToggle->mask().contains(adjustmentsToggle->rect().center()));
    EXPECT_FALSE(catalogToggle->mask().contains(catalogToggle->rect().topLeft()));
    EXPECT_FALSE(adjustmentsToggle->mask().contains(adjustmentsToggle->rect().topLeft()));
    EXPECT_FALSE(catalogToggle->property("pullTabRevealed").toBool());
    EXPECT_FALSE(adjustmentsToggle->property("pullTabRevealed").toBool());

    auto* drawerPage = workspace.findChild<QWidget*>(QStringLiteral("edgeDrawerPage"));
    ASSERT_NE(nullptr, drawerPage);
    const QPointF catalogRevealPoint = catalogToggle->geometry().topLeft() + QPoint(1, 1);
    ASSERT_FALSE(catalogToggle->mask().contains(QPoint(1, 1)));
    QHoverEvent revealZoneMove(
        QEvent::HoverMove, catalogRevealPoint, drawerPage->mapToGlobal(catalogRevealPoint), QPointF(-1.0, -1.0));
    QApplication::sendEvent(drawerPage, &revealZoneMove);
    EXPECT_TRUE(catalogToggle->property("pullTabRevealed").toBool());
    workspace.setCatalogDrawerOpen(false);
    EXPECT_FALSE(catalogToggle->property("pullTabRevealed").toBool());
    workspace.setCatalogDrawerOpen(true);
    EXPECT_TRUE(catalogToggle->property("pullTabRevealed").toBool());
    QHoverEvent revealZoneLeave(QEvent::HoverLeave, QPointF(-1.0, -1.0), QPointF(-1.0, -1.0), catalogRevealPoint);
    QApplication::sendEvent(drawerPage, &revealZoneLeave);
    EXPECT_FALSE(catalogToggle->property("pullTabRevealed").toBool());

    QEvent catalogEnter(QEvent::Enter);
    QApplication::sendEvent(catalogToggle, &catalogEnter);
    EXPECT_TRUE(catalogToggle->property("pullTabRevealed").toBool());
    QEvent catalogLeave(QEvent::Leave);
    QApplication::sendEvent(catalogToggle, &catalogLeave);
    EXPECT_FALSE(catalogToggle->property("pullTabRevealed").toBool());

    adjustmentsToggle->setFocus();
    QApplication::processEvents();
    EXPECT_TRUE(adjustmentsToggle->property("pullTabRevealed").toBool());
    catalogToggle->setFocus();
    QApplication::processEvents();
    EXPECT_TRUE(catalogToggle->property("pullTabRevealed").toBool());
    EXPECT_FALSE(adjustmentsToggle->property("pullTabRevealed").toBool());

    const bool initiallyOpen = workspace.isCatalogDrawerOpen();
    QKeyEvent press(QEvent::KeyPress, Qt::Key_Space, Qt::NoModifier);
    QKeyEvent release(QEvent::KeyRelease, Qt::Key_Space, Qt::NoModifier);
    QApplication::sendEvent(catalogToggle, &press);
    QApplication::sendEvent(catalogToggle, &release);
    QApplication::processEvents();
    EXPECT_NE(initiallyOpen, workspace.isCatalogDrawerOpen());
}

TEST(EdgeDrawerWorkspaceTest, SnapsAdjustmentsDownAndLeavesPanelControlsIndependent)
{
    auto* catalog = new QWidget();
    auto* editor = new QWidget();
    auto* adjustments = new QWidget();
    auto* slider = new QSlider(Qt::Horizontal, adjustments);
    auto* button = new QToolButton(adjustments);
    auto* scrollArea = new QScrollArea(adjustments);
    slider->setGeometry(10, 80, 180, 30);
    button->setGeometry(10, 120, 80, 30);
    scrollArea->setGeometry(10, 160, 180, 120);
    EdgeDrawerWorkspace workspace(catalog, editor, adjustments, settings::WorkspaceLayoutMode::EdgeDrawer);
    workspace.setReduceMotionAndEffects(true);
    workspace.resize(1000, 600);
    workspace.show();
    QApplication::processEvents();

    auto* handle = workspace.findChild<QToolButton*>(QStringLiteral("adjustmentsDrawerToggleButton"));
    ASSERT_NE(nullptr, handle);
    const QPoint press = handle->rect().center();
    QPoint pressGlobal = handle->mapToGlobal(press);

    sendGlobalMouseEvent(*handle, QEvent::MouseButtonPress, pressGlobal, Qt::LeftButton, Qt::LeftButton);
    sendGlobalMouseEvent(*handle, QEvent::MouseMove, pressGlobal + QPoint(0, 50), Qt::NoButton, Qt::LeftButton);
    EXPECT_EQ(50, adjustments->mask().boundingRect().top());
    EXPECT_EQ(550, adjustments->mask().boundingRect().height());
    int adjustmentsLeadingEdge = adjustments->mask().boundingRect().top();
    EXPECT_EQ(adjustmentsLeadingEdge, handle->geometry().bottom());
    processEventsFor(80);
    sendGlobalMouseEvent(
        *handle, QEvent::MouseButtonRelease, pressGlobal + QPoint(0, 50), Qt::LeftButton, Qt::NoButton);
    EXPECT_TRUE(workspace.isAdjustmentsDrawerOpen());
    EXPECT_EQ(0, adjustments->geometry().top());

    pressGlobal = handle->mapToGlobal(handle->rect().center());
    sendGlobalMouseEvent(*handle, QEvent::MouseButtonPress, pressGlobal, Qt::LeftButton, Qt::LeftButton);
    sendGlobalMouseEvent(*handle, QEvent::MouseMove, pressGlobal + QPoint(0, 70), Qt::NoButton, Qt::LeftButton);
    EXPECT_EQ(70, adjustments->mask().boundingRect().top());
    EXPECT_EQ(530, adjustments->mask().boundingRect().height());
    adjustmentsLeadingEdge = adjustments->mask().boundingRect().top();
    EXPECT_LT(handle->geometry().top(), adjustmentsLeadingEdge);
    EXPECT_EQ(handle->geometry().bottom(), adjustmentsLeadingEdge);
    processEventsFor(80);
    sendGlobalMouseEvent(
        *handle, QEvent::MouseButtonRelease, pressGlobal + QPoint(0, 70), Qt::LeftButton, Qt::NoButton);
    EXPECT_TRUE(workspace.isAdjustmentsDrawerOpen());
    EXPECT_EQ(70, adjustments->mask().boundingRect().top());

    pressGlobal = handle->mapToGlobal(handle->rect().center());
    sendGlobalMouseEvent(*handle, QEvent::MouseButtonPress, pressGlobal, Qt::LeftButton, Qt::LeftButton);
    sendGlobalMouseEvent(*handle, QEvent::MouseMove, pressGlobal + QPoint(0, 480), Qt::NoButton, Qt::LeftButton);
    processEventsFor(80);
    sendGlobalMouseEvent(
        *handle, QEvent::MouseButtonRelease, pressGlobal + QPoint(0, 480), Qt::LeftButton, Qt::NoButton);
    EXPECT_FALSE(workspace.isAdjustmentsDrawerOpen());
    EXPECT_TRUE(adjustments->isHidden());

    pressGlobal = handle->mapToGlobal(handle->rect().center());
    sendGlobalMouseEvent(*handle, QEvent::MouseButtonPress, pressGlobal, Qt::LeftButton, Qt::LeftButton);
    sendGlobalMouseEvent(*handle, QEvent::MouseMove, pressGlobal - QPoint(0, 20), Qt::NoButton, Qt::LeftButton);
    EXPECT_EQ(580, adjustments->mask().boundingRect().top());
    EXPECT_EQ(20, adjustments->mask().boundingRect().height());
    sendGlobalMouseEvent(
        *handle, QEvent::MouseButtonRelease, pressGlobal - QPoint(0, 20), Qt::LeftButton, Qt::NoButton);
    EXPECT_FALSE(workspace.isAdjustmentsDrawerOpen());
    EXPECT_TRUE(adjustments->isHidden());
    EXPECT_EQ(0, adjustments->geometry().top());

    handle->click();
    EXPECT_TRUE(workspace.isAdjustmentsDrawerOpen());
    EXPECT_EQ(0, adjustments->geometry().top());

    QWidget* const panelControls[] = {slider, button, scrollArea->viewport()};
    for (QWidget* control : panelControls)
    {
        const QPoint controlPress = control->rect().center();
        sendMouseEvent(*control, QEvent::MouseButtonPress, controlPress, Qt::LeftButton, Qt::LeftButton);
        sendMouseEvent(*control, QEvent::MouseMove, controlPress - QPoint(0, 90), Qt::NoButton, Qt::LeftButton);
        sendMouseEvent(
            *control, QEvent::MouseButtonRelease, controlPress - QPoint(0, 90), Qt::LeftButton, Qt::NoButton);
    }
    EXPECT_TRUE(workspace.isAdjustmentsDrawerOpen());
    EXPECT_EQ(0, adjustments->geometry().top());
}

TEST(EdgeDrawerWorkspaceTest, SnapsCatalogUpOnlyInsideClampedTenPercentThreshold)
{
    auto* catalog = new QWidget();
    auto* editor = new QWidget();
    auto* adjustments = new QWidget();
    EdgeDrawerWorkspace workspace(catalog, editor, adjustments, settings::WorkspaceLayoutMode::EdgeDrawer);
    workspace.setReduceMotionAndEffects(true);
    workspace.resize(1000, 600);
    workspace.show();
    QApplication::processEvents();

    auto* handle = workspace.findChild<QToolButton*>(QStringLiteral("catalogDrawerToggleButton"));
    ASSERT_NE(nullptr, handle);
    const QPoint press = handle->rect().center();
    QPoint pressGlobal = handle->mapToGlobal(press);

    sendGlobalMouseEvent(*handle, QEvent::MouseButtonPress, pressGlobal, Qt::LeftButton, Qt::LeftButton);
    sendGlobalMouseEvent(*handle, QEvent::MouseMove, pressGlobal - QPoint(0, 50), Qt::NoButton, Qt::LeftButton);
    EXPECT_EQ(550, catalog->mask().boundingRect().height());
    int catalogLeadingEdge = catalog->mask().boundingRect().bottom() + 1;
    EXPECT_EQ(catalogLeadingEdge - 1, handle->geometry().top());
    EXPECT_GE(handle->geometry().bottom(), catalogLeadingEdge);
    processEventsFor(80);
    sendGlobalMouseEvent(
        *handle, QEvent::MouseButtonRelease, pressGlobal - QPoint(0, 50), Qt::LeftButton, Qt::NoButton);
    EXPECT_TRUE(workspace.isCatalogDrawerOpen());
    EXPECT_EQ(0, catalog->geometry().top());

    pressGlobal = handle->mapToGlobal(handle->rect().center());
    sendGlobalMouseEvent(*handle, QEvent::MouseButtonPress, pressGlobal, Qt::LeftButton, Qt::LeftButton);
    sendGlobalMouseEvent(*handle, QEvent::MouseMove, pressGlobal - QPoint(0, 70), Qt::NoButton, Qt::LeftButton);
    EXPECT_EQ(530, catalog->mask().boundingRect().height());
    catalogLeadingEdge = catalog->mask().boundingRect().bottom() + 1;
    EXPECT_EQ(handle->geometry().top(), catalogLeadingEdge - 1);
    EXPECT_GE(handle->geometry().bottom(), catalogLeadingEdge);
    processEventsFor(80);
    sendGlobalMouseEvent(
        *handle, QEvent::MouseButtonRelease, pressGlobal - QPoint(0, 70), Qt::LeftButton, Qt::NoButton);
    EXPECT_TRUE(workspace.isCatalogDrawerOpen());
    EXPECT_EQ(530, catalog->mask().boundingRect().height());

    pressGlobal = handle->mapToGlobal(handle->rect().center());
    sendGlobalMouseEvent(*handle, QEvent::MouseButtonPress, pressGlobal, Qt::LeftButton, Qt::LeftButton);
    sendGlobalMouseEvent(*handle, QEvent::MouseMove, pressGlobal - QPoint(0, 480), Qt::NoButton, Qt::LeftButton);
    processEventsFor(80);
    sendGlobalMouseEvent(
        *handle, QEvent::MouseButtonRelease, pressGlobal - QPoint(0, 480), Qt::LeftButton, Qt::NoButton);
    EXPECT_FALSE(workspace.isCatalogDrawerOpen());
    EXPECT_TRUE(catalog->isHidden());

    pressGlobal = handle->mapToGlobal(handle->rect().center());
    sendGlobalMouseEvent(*handle, QEvent::MouseButtonPress, pressGlobal, Qt::LeftButton, Qt::LeftButton);
    sendGlobalMouseEvent(*handle, QEvent::MouseMove, pressGlobal + QPoint(0, 20), Qt::NoButton, Qt::LeftButton);
    EXPECT_EQ(20, catalog->mask().boundingRect().height());
    sendGlobalMouseEvent(
        *handle, QEvent::MouseButtonRelease, pressGlobal + QPoint(0, 20), Qt::LeftButton, Qt::NoButton);
    EXPECT_FALSE(workspace.isCatalogDrawerOpen());
    EXPECT_TRUE(catalog->isHidden());
    EXPECT_EQ(0, catalog->geometry().top());
}

TEST(EdgeDrawerWorkspaceTest, PartialDrawersUseTheirVisibleHeightForScrollRange)
{
    auto makeScrollableSurface = [](QScrollArea*& scrollArea) {
        auto* surface = new QWidget();
        auto* layout = new QVBoxLayout(surface);
        layout->setContentsMargins(0, 0, 0, 0);
        scrollArea = new QScrollArea(surface);
        auto* content = new QWidget(scrollArea);
        content->setFixedSize(200, 1200);
        scrollArea->setWidget(content);
        layout->addWidget(scrollArea);
        return surface;
    };

    QScrollArea* catalogScrollArea = nullptr;
    QScrollArea* adjustmentsScrollArea = nullptr;
    QWidget* catalog = makeScrollableSurface(catalogScrollArea);
    QWidget* adjustments = makeScrollableSurface(adjustmentsScrollArea);
    auto* editor = new QWidget();
    EdgeDrawerWorkspace workspace(catalog, editor, adjustments, settings::WorkspaceLayoutMode::EdgeDrawer);
    workspace.setReduceMotionAndEffects(true);
    workspace.resize(1000, 600);
    workspace.show();
    QApplication::processEvents();

    const int catalogOpenViewportHeight = catalogScrollArea->viewport()->height();
    const int catalogOpenMinimum = catalogScrollArea->verticalScrollBar()->minimum();
    const int catalogOpenMaximum = catalogScrollArea->verticalScrollBar()->maximum();
    const int catalogOpenPageStep = catalogScrollArea->verticalScrollBar()->pageStep();
    const int adjustmentsOpenViewportHeight = adjustmentsScrollArea->viewport()->height();
    const int adjustmentsOpenMinimum = adjustmentsScrollArea->verticalScrollBar()->minimum();
    const int adjustmentsOpenMaximum = adjustmentsScrollArea->verticalScrollBar()->maximum();
    const int adjustmentsOpenPageStep = adjustmentsScrollArea->verticalScrollBar()->pageStep();

    auto* catalogHandle = workspace.findChild<QToolButton*>(QStringLiteral("catalogDrawerToggleButton"));
    auto* adjustmentsHandle = workspace.findChild<QToolButton*>(QStringLiteral("adjustmentsDrawerToggleButton"));
    ASSERT_NE(nullptr, catalogHandle);
    ASSERT_NE(nullptr, adjustmentsHandle);

    QPoint pressGlobal = catalogHandle->mapToGlobal(catalogHandle->rect().center());
    sendGlobalMouseEvent(*catalogHandle, QEvent::MouseButtonPress, pressGlobal, Qt::LeftButton, Qt::LeftButton);
    sendGlobalMouseEvent(*catalogHandle, QEvent::MouseMove, pressGlobal - QPoint(0, 180), Qt::NoButton, Qt::LeftButton);
    processEventsFor(250);
    sendGlobalMouseEvent(
        *catalogHandle, QEvent::MouseButtonRelease, pressGlobal - QPoint(0, 180), Qt::LeftButton, Qt::NoButton);
    QApplication::processEvents();
    EXPECT_EQ(420, catalog->mask().boundingRect().height());
    EXPECT_LT(catalogScrollArea->viewport()->height(), catalogOpenViewportHeight);
    EXPECT_EQ(catalogOpenMinimum, catalogScrollArea->verticalScrollBar()->minimum());
    EXPECT_GT(catalogScrollArea->verticalScrollBar()->maximum(), catalogOpenMaximum);
    EXPECT_LT(catalogScrollArea->verticalScrollBar()->pageStep(), catalogOpenPageStep);
    catalogScrollArea->verticalScrollBar()->setValue(catalogScrollArea->verticalScrollBar()->maximum());
    QApplication::processEvents();
    const int catalogContentBottom =
        catalogScrollArea->widget()->mapTo(catalog, QPoint(0, catalogScrollArea->widget()->height())).y();
    EXPECT_LE(catalogContentBottom, catalog->mask().boundingRect().bottom() + 1);

    pressGlobal = adjustmentsHandle->mapToGlobal(adjustmentsHandle->rect().center());
    sendGlobalMouseEvent(*adjustmentsHandle, QEvent::MouseButtonPress, pressGlobal, Qt::LeftButton, Qt::LeftButton);
    sendGlobalMouseEvent(
        *adjustmentsHandle, QEvent::MouseMove, pressGlobal + QPoint(0, 180), Qt::NoButton, Qt::LeftButton);
    processEventsFor(250);
    sendGlobalMouseEvent(
        *adjustmentsHandle, QEvent::MouseButtonRelease, pressGlobal + QPoint(0, 180), Qt::LeftButton, Qt::NoButton);
    QApplication::processEvents();
    EXPECT_EQ(180, adjustments->mask().boundingRect().top());
    EXPECT_LT(adjustmentsScrollArea->viewport()->height(), adjustmentsOpenViewportHeight);
    EXPECT_EQ(adjustmentsOpenMinimum, adjustmentsScrollArea->verticalScrollBar()->minimum());
    EXPECT_GT(adjustmentsScrollArea->verticalScrollBar()->maximum(), adjustmentsOpenMaximum);
    EXPECT_LT(adjustmentsScrollArea->verticalScrollBar()->pageStep(), adjustmentsOpenPageStep);
    const int clippedAdjustmentsContentTop = adjustmentsScrollArea->widget()->mapTo(adjustments, QPoint()).y();
    EXPECT_LT(clippedAdjustmentsContentTop, adjustments->mask().boundingRect().top());
    EXPECT_GT(adjustmentsScrollArea->verticalScrollBar()->value(), adjustmentsOpenMinimum);
    adjustmentsScrollArea->verticalScrollBar()->setValue(adjustmentsScrollArea->verticalScrollBar()->minimum());
    QApplication::processEvents();
    const int adjustmentsContentTop = adjustmentsScrollArea->widget()->mapTo(adjustments, QPoint()).y();
    EXPECT_GE(adjustmentsContentTop, adjustments->mask().boundingRect().top());

    workspace.setCatalogDrawerOpen(true);
    workspace.setAdjustmentsDrawerOpen(true);
    QApplication::processEvents();
    EXPECT_EQ(catalogOpenMinimum, catalogScrollArea->verticalScrollBar()->minimum());
    EXPECT_EQ(catalogOpenMaximum, catalogScrollArea->verticalScrollBar()->maximum());
    EXPECT_EQ(catalogOpenPageStep, catalogScrollArea->verticalScrollBar()->pageStep());
    EXPECT_EQ(adjustmentsOpenMinimum, adjustmentsScrollArea->verticalScrollBar()->minimum());
    EXPECT_EQ(adjustmentsOpenMaximum, adjustmentsScrollArea->verticalScrollBar()->maximum());
    EXPECT_EQ(adjustmentsOpenPageStep, adjustmentsScrollArea->verticalScrollBar()->pageStep());
}

TEST(EdgeDrawerWorkspaceTest, ProjectsFitAndPreservesManualAndPhysicalPixelScales)
{
    auto* catalog = new QWidget();
    auto* preview = new editor::PreviewWidget();
    auto* adjustments = new QWidget();
    EdgeDrawerWorkspace workspace(
        catalog, preview, adjustments, settings::WorkspaceLayoutMode::EdgeDrawer, preview, true);
    workspace.resize(1000, 600);
    workspace.show();
    QImage image(2000, 500, QImage::Format_RGB32);
    image.fill(Qt::red);
    preview->showPreview(image);
    QApplication::processEvents();

    const QRectF openViewport = preview->presentationViewport();
    const qreal openFitScale = preview->presentationScale();
    EXPECT_GT(openViewport.left(), 0.0);
    EXPECT_LT(openViewport.right(), preview->width());

    workspace.setCatalogDrawerOpen(false);
    const QRectF closedViewport = preview->presentationViewport();
    EXPECT_DOUBLE_EQ(0.0, closedViewport.left());
    EXPECT_GT(closedViewport.width(), openViewport.width());
    EXPECT_GT(preview->presentationScale(), openFitScale);

    workspace.setAdjustmentsDrawerOpen(false);
    const QRectF drawersClosedViewport = preview->presentationViewport();
    EXPECT_DOUBLE_EQ(qreal(preview->width()), drawersClosedViewport.right());
    EXPECT_GT(drawersClosedViewport.width(), closedViewport.width());

    preview->showSourcePixelsAt100Percent();
    const qreal physicalPixelScale = preview->presentationScale();
    workspace.setCatalogDrawerOpen(true);
    workspace.setAdjustmentsDrawerOpen(true);
    EXPECT_FALSE(preview->isFitToWindow());
    EXPECT_DOUBLE_EQ(physicalPixelScale, preview->presentationScale());

    preview->zoomOut();
    const qreal manualScale = preview->presentationScale();
    workspace.setCatalogDrawerOpen(false);
    EXPECT_FALSE(preview->isFitToWindow());
    EXPECT_DOUBLE_EQ(manualScale, preview->presentationScale());

    preview->beginCropEditing(image, {});
    sendMouseEvent(*preview, QEvent::MouseButtonPress, {300, 200}, Qt::LeftButton, Qt::LeftButton);
    sendMouseEvent(*preview, QEvent::MouseMove, {500, 350}, Qt::NoButton, Qt::LeftButton);
    sendMouseEvent(*preview, QEvent::MouseButtonRelease, {500, 350}, Qt::LeftButton, Qt::NoButton);
    EXPECT_FALSE(workspace.isCatalogDrawerOpen());
    EXPECT_TRUE(preview->isCropEditing());
}

TEST(EdgeDrawerWorkspaceTest, ResizeCompletesInterruptedAnimationAtItsTarget)
{
    auto* catalog = new QWidget();
    auto* editor = new QWidget();
    auto* adjustments = new QWidget();
    EdgeDrawerWorkspace workspace(catalog, editor, adjustments, settings::WorkspaceLayoutMode::EdgeDrawer);
    workspace.resize(1000, 600);
    workspace.show();
    QApplication::processEvents();

    workspace.setCatalogDrawerOpen(false);
    processEventsFor(30);
    EXPECT_FALSE(catalog->isHidden());
    EXPECT_GT(catalog->mask().boundingRect().height(), 0);
    EXPECT_LT(catalog->mask().boundingRect().height(), 600);

    workspace.resize(900, 500);
    QApplication::processEvents();
    EXPECT_FALSE(workspace.isCatalogDrawerOpen());
    EXPECT_TRUE(catalog->isHidden());

    workspace.setCatalogDrawerOpen(true);
    processEventsFor(260);
    EXPECT_TRUE(workspace.isCatalogDrawerOpen());
    EXPECT_EQ(0, catalog->geometry().top());

    workspace.setCatalogDrawerOpen(false);
    processEventsFor(30);
    EXPECT_FALSE(catalog->isHidden());
    EXPECT_GT(catalog->mask().boundingRect().height(), 0);
    EXPECT_LT(catalog->mask().boundingRect().height(), 500);
    processEventsFor(260);
    EXPECT_TRUE(catalog->isHidden());
}

TEST(EdgeDrawerWorkspaceTest, ReducedMotionAndResizeCompleteAdjustmentsAtItsTarget)
{
    auto* catalog = new QWidget();
    auto* editor = new QWidget();
    auto* adjustments = new QWidget();
    EdgeDrawerWorkspace workspace(catalog, editor, adjustments, settings::WorkspaceLayoutMode::EdgeDrawer);
    workspace.resize(1000, 600);
    workspace.show();
    QApplication::processEvents();

    workspace.setAdjustmentsDrawerOpen(false);
    processEventsFor(30);
    EXPECT_FALSE(adjustments->isHidden());
    EXPECT_GT(adjustments->mask().boundingRect().top(), 0);
    EXPECT_LT(adjustments->mask().boundingRect().top(), 600);

    workspace.setReduceMotionAndEffects(true);
    EXPECT_FALSE(workspace.isAdjustmentsDrawerOpen());
    EXPECT_TRUE(adjustments->isHidden());

    workspace.setReduceMotionAndEffects(false);
    workspace.setAdjustmentsDrawerOpen(true);
    processEventsFor(30);
    EXPECT_FALSE(adjustments->isHidden());
    EXPECT_GT(adjustments->mask().boundingRect().top(), 0);
    EXPECT_LT(adjustments->mask().boundingRect().top(), 600);

    workspace.resize(900, 500);
    QApplication::processEvents();
    EXPECT_TRUE(workspace.isAdjustmentsDrawerOpen());
    EXPECT_EQ(0, adjustments->geometry().top());
}

TEST(EdgeDrawerWorkspaceTest, RestoresTerminalStateWidthsAndAccessibleActions)
{
    auto* catalog = new QWidget();
    auto* editor = new QWidget();
    auto* adjustments = new QWidget();
    EdgeDrawerWorkspace workspace(catalog, editor, adjustments, settings::WorkspaceLayoutMode::EdgeDrawer);
    workspace.resize(1000, 600);
    workspace.restoreDrawerState({false, true, 340, 300, settings::WorkspaceDrawer::Adjustments});
    workspace.show();
    QApplication::processEvents();

    auto* catalogToggle = workspace.findChild<QToolButton*>(QStringLiteral("catalogDrawerToggleButton"));
    auto* adjustmentsToggle = workspace.findChild<QToolButton*>(QStringLiteral("adjustmentsDrawerToggleButton"));
    ASSERT_NE(nullptr, catalogToggle);
    ASSERT_NE(nullptr, adjustmentsToggle);
    EXPECT_FALSE(workspace.isCatalogDrawerOpen());
    EXPECT_TRUE(workspace.isAdjustmentsDrawerOpen());
    EXPECT_EQ(340, catalog->width());
    EXPECT_EQ(300, adjustments->width());
    EXPECT_EQ(settings::WorkspaceDrawer::Adjustments, workspace.drawerState().lastActive);
    EXPECT_EQ(Qt::TabFocus, catalogToggle->focusPolicy());
    EXPECT_FALSE(catalogToggle->accessibleName().isEmpty());
    EXPECT_FALSE(adjustmentsToggle->accessibleDescription().isEmpty());
}

TEST(EdgeDrawerWorkspaceTest, EscapePreservesCropThenClosesFocusedAndLastActiveDrawers)
{
    auto* catalog = new QWidget();
    auto* preview = new editor::PreviewWidget();
    auto* adjustments = new QWidget();
    auto* catalogInput = new QLineEdit(catalog);
    auto* adjustmentsInput = new QLineEdit(adjustments);
    EdgeDrawerWorkspace workspace(
        catalog, preview, adjustments, settings::WorkspaceLayoutMode::EdgeDrawer, preview, true);
    workspace.resize(1000, 600);
    workspace.restoreDrawerState({true, true, 280, 280, settings::WorkspaceDrawer::Catalog});
    workspace.show();
    QApplication::processEvents();

    bool cropCancelled = false;
    QObject::connect(preview, &editor::PreviewWidget::cropEditingCancelled, [&cropCancelled] { cropCancelled = true; });
    QImage image(800, 600, QImage::Format_RGB32);
    preview->beginCropEditing(image, {});
    adjustmentsInput->setFocus();
    QKeyEvent cropEscape(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
    QApplication::sendEvent(&workspace, &cropEscape);
    EXPECT_TRUE(cropCancelled);
    EXPECT_TRUE(workspace.isCatalogDrawerOpen());
    EXPECT_TRUE(workspace.isAdjustmentsDrawerOpen());

    preview->endCropEditing();
    adjustmentsInput->setFocus();
    QKeyEvent focusedEscape(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
    QApplication::sendEvent(&workspace, &focusedEscape);
    EXPECT_FALSE(workspace.isAdjustmentsDrawerOpen());
    EXPECT_TRUE(workspace.isCatalogDrawerOpen());

    catalogInput->clearFocus();
    preview->setFocus();
    QKeyEvent lastActiveEscape(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
    QApplication::sendEvent(&workspace, &lastActiveEscape);
    EXPECT_FALSE(workspace.isCatalogDrawerOpen());
}

TEST(EdgeDrawerWorkspaceTest, CropContextStripOverlaysPreviewAcrossDockedAndEdgeModes)
{
    auto* catalog = new QWidget();
    auto* editorSurface = new QWidget();
    auto* adjustments = new QWidget();
    auto* preview = new editor::PreviewWidget(editorSurface);
    auto* editorLayout = new QVBoxLayout(editorSurface);
    editorLayout->setContentsMargins(0, 0, 0, 0);
    editorLayout->addWidget(preview);
    auto* strip = new QWidget(editorSurface);
    auto* stripLayout = new QVBoxLayout(strip);
    auto* apply = new QToolButton(strip);
    apply->setText(QStringLiteral("Apply"));
    stripLayout->addWidget(apply);

    EdgeDrawerWorkspace workspace(
        catalog, editorSurface, adjustments, settings::WorkspaceLayoutMode::Docked, preview, true);
    workspace.setCropContextStrip(strip);
    workspace.resize(1000, 600);
    workspace.show();
    QApplication::processEvents();
    const QSize dockedPreviewSize = preview->size();

    int applyCount = 0;
    QObject::connect(apply, &QToolButton::clicked, [&applyCount] { ++applyCount; });
    workspace.setCropContextStripOpen(true);
    QApplication::processEvents();
    EXPECT_TRUE(strip->isVisible());
    EXPECT_EQ(dockedPreviewSize, preview->size());
    EXPECT_EQ(preview->geometry().top(), strip->geometry().top());
    EXPECT_EQ(qreal(strip->height()), preview->presentationViewport().top());
    apply->click();
    EXPECT_EQ(1, applyCount);

    workspace.setLayoutMode(settings::WorkspaceLayoutMode::EdgeDrawer);
    QApplication::processEvents();
    EXPECT_EQ(editorSurface->rect(), preview->geometry());
    EXPECT_EQ(preview->geometry().top(), strip->geometry().top());
    EXPECT_GT(preview->presentationViewport().left(), 0.0);
    EXPECT_EQ(qreal(strip->height()), preview->presentationViewport().top());

    workspace.setReduceMotionAndEffects(false);
    workspace.setCropContextStripOpen(false);
    processEventsFor(30);
    EXPECT_TRUE(strip->isVisible());
    QEvent deactivate(QEvent::WindowDeactivate);
    QApplication::sendEvent(&workspace, &deactivate);
    EXPECT_FALSE(strip->isVisible());
    EXPECT_DOUBLE_EQ(0.0, preview->presentationViewport().top());
}

TEST(EdgeDrawerWorkspaceTest, DistractionFreeRestoresEdgeDrawerAndCropPresentation)
{
    auto* catalog = new QWidget();
    auto* editorSurface = new QWidget();
    auto* adjustments = new QWidget();
    auto* preview = new editor::PreviewWidget(editorSurface);
    auto* editorLayout = new QVBoxLayout(editorSurface);
    editorLayout->setContentsMargins(0, 0, 0, 0);
    editorLayout->addWidget(preview);
    auto* strip = new QWidget(editorSurface);
    auto* stripLayout = new QVBoxLayout(strip);
    stripLayout->addWidget(new QToolButton(strip));
    EdgeDrawerWorkspace workspace(
        catalog, editorSurface, adjustments, settings::WorkspaceLayoutMode::EdgeDrawer, preview, true);
    workspace.setCropContextStrip(strip);
    workspace.restoreDrawerState({true, false, 280, 280, settings::WorkspaceDrawer::Catalog});
    workspace.resize(1000, 600);
    workspace.show();
    workspace.setCropContextStripOpen(true);
    QApplication::processEvents();

    auto* catalogToggle = workspace.findChild<QToolButton*>(QStringLiteral("catalogDrawerToggleButton"));
    auto* adjustmentsToggle = workspace.findChild<QToolButton*>(QStringLiteral("adjustmentsDrawerToggleButton"));
    ASSERT_NE(nullptr, catalogToggle);
    ASSERT_NE(nullptr, adjustmentsToggle);
    const settings::DrawerWorkspaceState preferredState = workspace.drawerState();

    workspace.setDistractionFree(true);
    QApplication::processEvents();
    EXPECT_TRUE(workspace.isDistractionFree());
    EXPECT_FALSE(workspace.isCatalogDrawerOpen());
    EXPECT_FALSE(workspace.isAdjustmentsDrawerOpen());
    EXPECT_FALSE(workspace.isCropContextStripOpen());
    EXPECT_TRUE(catalogToggle->isHidden());
    EXPECT_TRUE(adjustmentsToggle->isHidden());
    EXPECT_TRUE(strip->isHidden());
    EXPECT_DOUBLE_EQ(0.0, preview->presentationViewport().left());
    EXPECT_DOUBLE_EQ(0.0, preview->presentationViewport().top());
    EXPECT_DOUBLE_EQ(qreal(preview->width()), preview->presentationViewport().right());
    EXPECT_EQ(preferredState.catalogOpen, workspace.drawerState().catalogOpen);
    EXPECT_EQ(preferredState.adjustmentsOpen, workspace.drawerState().adjustmentsOpen);

    workspace.setDistractionFree(false);
    QApplication::processEvents();
    EXPECT_FALSE(workspace.isDistractionFree());
    EXPECT_TRUE(workspace.isCatalogDrawerOpen());
    EXPECT_FALSE(workspace.isAdjustmentsDrawerOpen());
    EXPECT_TRUE(workspace.isCropContextStripOpen());
    EXPECT_FALSE(catalogToggle->isHidden());
    EXPECT_FALSE(adjustmentsToggle->isHidden());
    EXPECT_FALSE(strip->isHidden());
    EXPECT_GT(preview->presentationViewport().left(), 0.0);
    EXPECT_EQ(qreal(strip->height()), preview->presentationViewport().top());
    EXPECT_DOUBLE_EQ(qreal(preview->width()), preview->presentationViewport().right());
}

TEST(EdgeDrawerWorkspaceTest, DistractionFreeTemporarilyHidesDockedPanels)
{
    auto* catalog = new QWidget();
    auto* editor = new QWidget();
    auto* adjustments = new QWidget();
    EdgeDrawerWorkspace workspace(catalog, editor, adjustments, settings::WorkspaceLayoutMode::Docked, nullptr, true);
    workspace.resize(1000, 600);
    workspace.show();
    QApplication::processEvents();
    auto* splitter = workspace.findChild<QSplitter*>(QStringLiteral("workspaceSplitter"));
    ASSERT_NE(nullptr, splitter);
    const QList<int> dockedSizes = splitter->sizes();
    const settings::DrawerWorkspaceState preferredState = workspace.drawerState();

    workspace.setDistractionFree(true);
    QApplication::processEvents();
    EXPECT_TRUE(workspace.isDistractionFree());
    EXPECT_TRUE(catalog->isHidden());
    EXPECT_FALSE(editor->isHidden());
    EXPECT_TRUE(adjustments->isHidden());
    EXPECT_TRUE(splitter->isVisible());
    EXPECT_EQ(preferredState.catalogWidth, workspace.drawerState().catalogWidth);
    EXPECT_EQ(preferredState.adjustmentsWidth, workspace.drawerState().adjustmentsWidth);

    workspace.setDistractionFree(false);
    QApplication::processEvents();
    EXPECT_FALSE(workspace.isDistractionFree());
    EXPECT_FALSE(catalog->isHidden());
    EXPECT_FALSE(editor->isHidden());
    EXPECT_FALSE(adjustments->isHidden());
    EXPECT_EQ(dockedSizes, splitter->sizes());
}

TEST(EdgeDrawerWorkspaceTest, DeactivateAndDpiChangeCompletePartialDrawerTransitions)
{
    auto* catalog = new QWidget();
    auto* editor = new QWidget();
    auto* adjustments = new QWidget();
    EdgeDrawerWorkspace workspace(catalog, editor, adjustments, settings::WorkspaceLayoutMode::EdgeDrawer);
    workspace.resize(1000, 600);
    workspace.show();
    QApplication::processEvents();

    workspace.setCatalogDrawerOpen(false);
    workspace.setAdjustmentsDrawerOpen(false);
    processEventsFor(30);
    EXPECT_LT(catalog->mask().boundingRect().height(), 600);
    EXPECT_GT(adjustments->mask().boundingRect().top(), 0);

    QEvent deactivate(QEvent::WindowDeactivate);
    QApplication::sendEvent(&workspace, &deactivate);
    EXPECT_TRUE(catalog->isHidden());
    EXPECT_TRUE(adjustments->isHidden());

    workspace.setCatalogDrawerOpen(true);
    workspace.setAdjustmentsDrawerOpen(true);
    processEventsFor(30);
    QEvent dpiChange(QEvent::DevicePixelRatioChange);
    QApplication::sendEvent(&workspace, &dpiChange);
    EXPECT_FALSE(catalog->isHidden());
    EXPECT_FALSE(adjustments->isHidden());
    EXPECT_EQ(600, catalog->mask().boundingRect().height());
    EXPECT_EQ(0, adjustments->mask().boundingRect().top());
}

}  // namespace
}  // namespace flexraw::ui::mainwindow
