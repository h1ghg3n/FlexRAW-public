#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

#include <QApplication>
#include <QImage>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QWheelEvent>

#include <gtest/gtest.h>

#include "preview_camera_projection.h"
#include "preview_widget.h"

namespace flexraw::ui::editor
{
namespace
{

// 목적: Preview frame 중앙과 가장자리의 표시 위치를 구별하는 image 생성
// 입력: 없음
// 출력: 중앙이 파란색이고 가장자리가 빨간색인 640x480 image
[[nodiscard]] QImage navigationImage()
{
    QImage image(640, 480, QImage::Format_RGB32);
    image.fill(Qt::red);
    QPainter painter(&image);
    painter.fillRect(160, 120, 320, 240, Qt::blue);
    return image;
}

// 목적: Qt test dependency 없이 PreviewWidget에 pointer event 전달
// 입력: widget: event 대상, type/position/button/buttons: pointer event 정보
// 출력: synchronous event handler 실행
void sendMouseEvent(
    PreviewWidget& widget, QEvent::Type type, const QPoint& position, Qt::MouseButton button, Qt::MouseButtons buttons)
{
    QMouseEvent event(type, QPointF(position), QPointF(widget.mapToGlobal(position)), button, buttons, Qt::NoModifier);
    QApplication::sendEvent(&widget, &event);
}

// 목적: widget의 현재 표시 frame에서 지정한 pixel 색 확인
// 입력: widget: PreviewWidget, position: widget pixel 좌표
// 출력: 현재 화면의 pixel 색
[[nodiscard]] QColor displayedColor(const PreviewWidget& widget, const QPoint& position)
{
    const QPixmap pixmap = widget.pixmap(Qt::ReturnByValue);
    return pixmap.toImage().pixelColor(position);
}

// 목적: floating-point Preview projection rectangle을 안정적인 tolerance로 비교
// 입력: actual/expected: widget 좌표 rectangle
// 출력: GoogleTest expectation 네 개 기록
void expectRectNear(const QRectF& actual, const QRectF& expected)
{
    EXPECT_NEAR(actual.x(), expected.x(), 0.001);
    EXPECT_NEAR(actual.y(), expected.y(), 0.001);
    EXPECT_NEAR(actual.width(), expected.width(), 0.001);
    EXPECT_NEAR(actual.height(), expected.height(), 0.001);
}

// 목적: 좌우 네 구간을 None/Shadow/Highlight/None으로 나눈 checked hard clipping map 생성
// 입력: width/height: Preview geometry
// 출력: 각 구간의 좌표 확인에 사용할 immutable packed map
[[nodiscard]] std::optional<core::client::PreviewHardClippingMap> bandedHardClippingMap(std::uint32_t width,
                                                                                        std::uint32_t height)
{
    const std::size_t pixelCount = static_cast<std::size_t>(width) * height;
    std::vector<std::uint8_t> packed((pixelCount + 3U) / 4U, 0);
    for (std::uint32_t row = 0; row < height; ++row)
    {
        for (std::uint32_t column = 0; column < width; ++column)
        {
            const std::uint8_t code = column >= width / 4U && column < width / 2U        ? 1U
                                      : column >= width / 2U && column < width * 3U / 4U ? 2U
                                                                                         : 0U;
            const std::size_t pixelIndex = static_cast<std::size_t>(row) * width + column;
            packed[pixelIndex / 4U] |= static_cast<std::uint8_t>(code << ((pixelIndex % 4U) * 2U));
        }
    }
    return core::client::PreviewHardClippingMap::create(width, height, std::move(packed));
}

// 목적: source pixel 중심을 현재 Preview camera의 widget 좌표로 변환
// 입력: widget: projection owner, sourcePoint/sourceSize: Final Preview pixel 위치와 geometry
// 출력: overlay 색을 sampling할 widget pixel
[[nodiscard]] QPoint projectedPoint(const PreviewWidget& widget, const QPoint& sourcePoint, const QSize& sourceSize)
{
    const QRectF target = widget.presentationImageRect();
    return {qFloor(target.left() + (sourcePoint.x() + 0.5) * target.width() / sourceSize.width()),
            qFloor(target.top() + (sourcePoint.y() + 0.5) * target.height() / sourceSize.height())};
}

TEST(PreviewWidgetTest, RendersPreviewAfterResize)
{
    PreviewWidget widget;
    widget.resize(960, 640);
    widget.show();

    QImage image(2400, 1600, QImage::Format_RGBA8888);
    image.fill(Qt::red);
    widget.showPreview(image);
    widget.resize(720, 480);
    QApplication::processEvents();

    EXPECT_FALSE(widget.pixmap(Qt::ReturnByValue).isNull());
}

TEST(PreviewWidgetTest, PublishesViewportSizeAfterResize)
{
    PreviewWidget widget;
    QSize observedSize;
    int resizeCount = 0;
    QObject::connect(&widget, &PreviewWidget::viewportSizeChanged, [&](const QSize& size) {
        observedSize = size;
        ++resizeCount;
    });
    widget.resize(960, 640);
    widget.show();
    QApplication::processEvents();

    widget.resize(720, 480);
    QApplication::processEvents();

    EXPECT_GT(resizeCount, 0);
    EXPECT_EQ(observedSize, QSize(720, 480));
}

TEST(PreviewWidgetTest, FitsThenShowsPreviewPixelsAtPhysical100Percent)
{
    PreviewWidget widget;
    widget.resize(320, 240);
    widget.show();
    widget.showPreview(navigationImage());

    EXPECT_EQ(displayedColor(widget, {5, 5}), QColor(Qt::red));
    widget.showSourcePixelsAt100Percent();
    EXPECT_EQ(displayedColor(widget, {5, 5}), QColor(Qt::blue));
    EXPECT_EQ(widget.cursor().shape(), Qt::OpenHandCursor);

    widget.zoomOut();
    EXPECT_EQ(displayedColor(widget, {5, 5}), QColor(Qt::red));
    widget.zoomIn();
    EXPECT_EQ(displayedColor(widget, {5, 5}), QColor(Qt::blue));
    widget.fitToWindow();
    EXPECT_EQ(displayedColor(widget, {5, 5}), QColor(Qt::red));
    EXPECT_NE(widget.cursor().shape(), Qt::OpenHandCursor);
}

TEST(PreviewWidgetTest, RequestsVisibleSourceRegionAndCompositesDetailAtPhysical100Percent)
{
    PreviewWidget widget;
    widget.resize(320, 240);
    widget.show();
    QImage fallback(640, 480, QImage::Format_RGB32);
    fallback.fill(Qt::red);
    widget.showPreview(fallback);
    widget.setSourcePixelReference({17}, {1280, 960});

    core::client::PreviewRequestId requestedFrame;
    core::client::PreviewSourceRegion requestedRegion;
    int requestCount = 0;
    int clearCount = 0;
    QObject::connect(&widget,
                     &PreviewWidget::sourceDetailRequested,
                     [&](core::client::PreviewRequestId requestId, core::client::PreviewSourceRegion region) {
                         requestedFrame = requestId;
                         requestedRegion = region;
                         ++requestCount;
                     });
    QObject::connect(&widget, &PreviewWidget::sourceDetailCleared, [&] { ++clearCount; });

    widget.showSourcePixelsAt100Percent();

    ASSERT_EQ(1, requestCount);
    EXPECT_EQ(17U, requestedFrame.value);
    EXPECT_TRUE(widget.isSourcePixelProjectionActive());
    EXPECT_GT(requestedRegion.width, 0U);
    EXPECT_GT(requestedRegion.height, 0U);
    EXPECT_LE(requestedRegion.width, 4096U);
    EXPECT_LE(requestedRegion.height, 4096U);
    QImage detail(
        static_cast<int>(requestedRegion.width), static_cast<int>(requestedRegion.height), QImage::Format_RGB32);
    detail.fill(Qt::green);
    widget.setSourceDetailPreview(detail, requestedRegion);
    EXPECT_TRUE(widget.hasSourceDetailPreview());
    EXPECT_EQ(QColor(Qt::green), displayedColor(widget, {widget.width() / 2, widget.height() / 2}));

    const core::client::PreviewSourceRegion firstRegion = requestedRegion;
    sendMouseEvent(widget, QEvent::MouseButtonPress, {160, 120}, Qt::LeftButton, Qt::LeftButton);
    sendMouseEvent(widget, QEvent::MouseMove, {260, 120}, Qt::NoButton, Qt::LeftButton);
    sendMouseEvent(widget, QEvent::MouseButtonRelease, {260, 120}, Qt::LeftButton, Qt::NoButton);
    EXPECT_EQ(2, requestCount);
    EXPECT_NE(firstRegion, requestedRegion);
    EXPECT_FALSE(widget.hasSourceDetailPreview());

    widget.fitToWindow();
    EXPECT_EQ(1, clearCount);
    EXPECT_FALSE(widget.isSourcePixelProjectionActive());
}

TEST(PreviewWidgetTest, AlignsHardClippingOverlayAcrossToggleFitManualPhysicalPanAndCrop)
{
    constexpr int ImageWidth = 400;
    constexpr int ImageHeight = 200;
    const QSize imageSize(ImageWidth, ImageHeight);
    QImage image(imageSize, QImage::Format_RGB32);
    image.fill(QColor(96, 96, 96));
    const std::optional<core::client::PreviewHardClippingMap> clippingMap =
        bandedHardClippingMap(ImageWidth, ImageHeight);
    ASSERT_TRUE(clippingMap.has_value());

    PreviewWidget widget;
    widget.resize(200, 100);
    widget.show();
    widget.showPreview(image);
    widget.setHardClippingOverlay(*clippingMap);
    EXPECT_TRUE(widget.hasHardClippingOverlay());
    EXPECT_FALSE(widget.isHardClippingOverlayVisible());

    widget.setHardClippingOverlayEnabled(true);
    EXPECT_TRUE(widget.isHardClippingOverlayEnabled());
    EXPECT_TRUE(widget.isHardClippingOverlayVisible());
    EXPECT_EQ(QColor(Qt::blue), displayedColor(widget, projectedPoint(widget, {150, 100}, imageSize)));
    EXPECT_EQ(QColor(Qt::red), displayedColor(widget, projectedPoint(widget, {250, 100}, imageSize)));
    EXPECT_EQ(QColor(96, 96, 96), displayedColor(widget, projectedPoint(widget, {50, 100}, imageSize)));

    widget.zoomIn();
    EXPECT_EQ(QColor(Qt::blue), displayedColor(widget, projectedPoint(widget, {150, 100}, imageSize)));
    EXPECT_EQ(QColor(Qt::red), displayedColor(widget, projectedPoint(widget, {250, 100}, imageSize)));

    widget.showSourcePixelsAt100Percent();
    EXPECT_EQ(QColor(Qt::blue), displayedColor(widget, projectedPoint(widget, {150, 100}, imageSize)));
    EXPECT_EQ(QColor(Qt::red), displayedColor(widget, projectedPoint(widget, {250, 100}, imageSize)));

    sendMouseEvent(widget, QEvent::MouseButtonPress, {100, 50}, Qt::LeftButton, Qt::LeftButton);
    sendMouseEvent(widget, QEvent::MouseMove, {500, 50}, Qt::NoButton, Qt::LeftButton);
    sendMouseEvent(widget, QEvent::MouseButtonRelease, {500, 50}, Qt::LeftButton, Qt::NoButton);
    EXPECT_EQ(QColor(96, 96, 96), displayedColor(widget, projectedPoint(widget, {50, 100}, imageSize)));
    EXPECT_EQ(QColor(Qt::blue), displayedColor(widget, projectedPoint(widget, {150, 100}, imageSize)));

    widget.beginCropEditing(image, {});
    EXPECT_FALSE(widget.isHardClippingOverlayVisible());
    EXPECT_EQ(QColor(96, 96, 96), displayedColor(widget, projectedPoint(widget, {150, 100}, imageSize)));
    widget.endCropEditing();
    EXPECT_TRUE(widget.isHardClippingOverlayVisible());
    EXPECT_EQ(QColor(Qt::blue), displayedColor(widget, projectedPoint(widget, {150, 100}, imageSize)));

    widget.setHardClippingOverlayEnabled(false);
    EXPECT_FALSE(widget.isHardClippingOverlayVisible());
    EXPECT_EQ(QColor(96, 96, 96), displayedColor(widget, projectedPoint(widget, {150, 100}, imageSize)));
    EXPECT_TRUE(widget.accessibleDescription().contains(QStringLiteral("off"), Qt::CaseInsensitive));
}

TEST(PreviewWidgetTest, PanClampsToFrameAndKeepsViewThroughUpdatedFrame)
{
    PreviewWidget widget;
    widget.resize(320, 240);
    widget.show();
    widget.showPreview(navigationImage());
    widget.showSourcePixelsAt100Percent();

    sendMouseEvent(widget, QEvent::MouseButtonPress, {160, 120}, Qt::LeftButton, Qt::LeftButton);
    sendMouseEvent(widget, QEvent::MouseMove, {1000, 900}, Qt::NoButton, Qt::LeftButton);
    sendMouseEvent(widget, QEvent::MouseButtonRelease, {1000, 900}, Qt::LeftButton, Qt::NoButton);
    EXPECT_EQ(displayedColor(widget, {5, 5}), QColor(Qt::red));
    EXPECT_EQ(widget.cursor().shape(), Qt::OpenHandCursor);

    QImage updated = navigationImage();
    updated.setPixelColor(5, 5, Qt::green);
    widget.showPreview(updated);
    EXPECT_EQ(displayedColor(widget, {5, 5}), QColor(Qt::green));

    QImage larger(1280, 960, QImage::Format_RGB32);
    larger.fill(Qt::red);
    QPainter painter(&larger);
    painter.fillRect(0, 0, 320, 240, Qt::green);
    painter.end();
    widget.showPreview(larger);
    EXPECT_EQ(displayedColor(widget, {5, 5}), QColor(Qt::green));

    widget.showMessage(QStringLiteral("Loading preview..."));
    EXPECT_TRUE(widget.pixmap(Qt::ReturnByValue).isNull());
    widget.showPreview(navigationImage());
    EXPECT_EQ(displayedColor(widget, {5, 5}), QColor(Qt::red));
    EXPECT_NE(widget.cursor().shape(), Qt::OpenHandCursor);
}

TEST(PreviewWidgetTest, PreservesFitProjectionAcrossInteractivePixelsDrawerViewportAndResize)
{
    PreviewWidget widget;
    widget.resize(800, 600);
    widget.show();
    QImage finalFrame(1600, 1200, QImage::Format_RGB32);
    finalFrame.fill(Qt::red);
    QImage interactiveFrame(400, 300, QImage::Format_RGB32);
    interactiveFrame.fill(Qt::blue);

    widget.showPreview(finalFrame);
    widget.setPresentationViewport({100.0, 0.0, 600.0, 600.0});
    const qreal drawerFitScale = widget.presentationScale();
    const QRectF drawerFitRect = widget.presentationImageRect();

    widget.replacePreviewPixels(interactiveFrame);
    EXPECT_TRUE(widget.isFitToWindow());
    EXPECT_DOUBLE_EQ(drawerFitScale, widget.presentationScale());
    expectRectNear(widget.presentationImageRect(), drawerFitRect);

    widget.setPresentationViewport(QRectF(widget.rect()));
    const qreal openFitScale = widget.presentationScale();
    const QRectF openFitRect = widget.presentationImageRect();
    EXPECT_GT(openFitScale, drawerFitScale);

    widget.resize(1000, 700);
    QApplication::processEvents();
    widget.setPresentationViewport({120.0, 0.0, 880.0, 700.0});
    const qreal resizedFitScale = widget.presentationScale();
    const QRectF resizedFitRect = widget.presentationImageRect();
    EXPECT_NE(resizedFitScale, openFitScale);
    EXPECT_NE(resizedFitRect, openFitRect);

    widget.showPreview(finalFrame);
    EXPECT_TRUE(widget.isFitToWindow());
    EXPECT_DOUBLE_EQ(resizedFitScale, widget.presentationScale());
    expectRectNear(widget.presentationImageRect(), resizedFitRect);
}

TEST(PreviewWidgetTest, PreservesPhysicalAndManualProjectionWithPanAcrossInteractivePixels)
{
    PreviewWidget widget;
    widget.resize(800, 600);
    widget.show();
    QImage finalFrame(1600, 1200, QImage::Format_RGB32);
    finalFrame.fill(Qt::red);
    QImage interactiveFrame(400, 300, QImage::Format_RGB32);
    interactiveFrame.fill(Qt::blue);
    widget.showPreview(finalFrame);
    widget.showSourcePixelsAt100Percent();

    sendMouseEvent(widget, QEvent::MouseButtonPress, {400, 300}, Qt::LeftButton, Qt::LeftButton);
    sendMouseEvent(widget, QEvent::MouseMove, {520, 380}, Qt::NoButton, Qt::LeftButton);
    sendMouseEvent(widget, QEvent::MouseButtonRelease, {520, 380}, Qt::LeftButton, Qt::NoButton);
    const qreal physicalPixelScale = widget.presentationScale();
    const QRectF pannedPhysicalRect = widget.presentationImageRect();

    widget.replacePreviewPixels(interactiveFrame);
    EXPECT_FALSE(widget.isFitToWindow());
    EXPECT_DOUBLE_EQ(physicalPixelScale, widget.presentationScale());
    expectRectNear(widget.presentationImageRect(), pannedPhysicalRect);

    widget.setPresentationViewport({100.0, 0.0, 700.0, 600.0});
    widget.resize(900, 650);
    QApplication::processEvents();
    widget.setPresentationViewport({100.0, 0.0, 800.0, 650.0});
    const QRectF resizedPhysicalRect = widget.presentationImageRect();
    widget.showPreview(finalFrame);
    EXPECT_DOUBLE_EQ(physicalPixelScale, widget.presentationScale());
    expectRectNear(widget.presentationImageRect(), resizedPhysicalRect);

    widget.zoomOut();
    const qreal manualScale = widget.presentationScale();
    const QRectF manualRect = widget.presentationImageRect();
    widget.replacePreviewPixels(interactiveFrame);
    EXPECT_DOUBLE_EQ(manualScale, widget.presentationScale());
    expectRectNear(widget.presentationImageRect(), manualRect);
    widget.showPreview(finalFrame);
    EXPECT_DOUBLE_EQ(manualScale, widget.presentationScale());
    expectRectNear(widget.presentationImageRect(), manualRect);
}

TEST(PreviewWidgetTest, WheelZoomsAroundPointerAndRespectsFrameBounds)
{
    PreviewWidget widget;
    widget.resize(320, 240);
    widget.show();
    QImage image(640, 480, QImage::Format_RGB32);
    image.fill(Qt::red);
    QPainter painter(&image);
    painter.fillRect(85, 85, 30, 30, Qt::green);
    painter.end();
    widget.showPreview(image);
    const QPoint anchor(50, 50);
    ASSERT_EQ(displayedColor(widget, anchor), QColor(Qt::green));
    QWheelEvent wheel(QPointF(anchor),
                      QPointF(widget.mapToGlobal(anchor)),
                      {},
                      {0, 120},
                      Qt::NoButton,
                      Qt::NoModifier,
                      Qt::NoScrollPhase,
                      false);
    QApplication::sendEvent(&widget, &wheel);

    EXPECT_TRUE(wheel.isAccepted());
    EXPECT_FALSE(widget.pixmap(Qt::ReturnByValue).isNull());
    EXPECT_EQ(widget.cursor().shape(), Qt::OpenHandCursor);
    EXPECT_EQ(displayedColor(widget, anchor), QColor(Qt::green));

    QWheelEvent pixelWheel(QPointF(anchor),
                           QPointF(widget.mapToGlobal(anchor)),
                           {0, 120},
                           {},
                           Qt::NoButton,
                           Qt::NoModifier,
                           Qt::ScrollUpdate,
                           false);
    QApplication::sendEvent(&widget, &pixelWheel);
    EXPECT_TRUE(pixelWheel.isAccepted());
    EXPECT_EQ(displayedColor(widget, anchor), QColor(Qt::green));
}

TEST(PreviewWidgetTest, SplitBeforeAndAfterSharesZoomPanAndDraggableDivider)
{
    PreviewWidget widget;
    widget.resize(320, 240);
    widget.show();
    QImage after(640, 480, QImage::Format_RGB32);
    after.fill(Qt::blue);
    QImage before(320, 240, QImage::Format_RGB32);
    before.fill(Qt::red);
    widget.showPreview(after);
    widget.setComparisonPreview(before);
    widget.setComparisonDisplayMode(PreviewWidget::ComparisonDisplayMode::Split);

    EXPECT_EQ(displayedColor(widget, {40, 120}), QColor(Qt::red));
    EXPECT_EQ(displayedColor(widget, {280, 120}), QColor(Qt::blue));
    sendMouseEvent(widget, QEvent::MouseButtonPress, {160, 120}, Qt::LeftButton, Qt::LeftButton);
    sendMouseEvent(widget, QEvent::MouseMove, {240, 120}, Qt::NoButton, Qt::LeftButton);
    sendMouseEvent(widget, QEvent::MouseButtonRelease, {240, 120}, Qt::LeftButton, Qt::NoButton);
    EXPECT_EQ(displayedColor(widget, {200, 120}), QColor(Qt::red));
    EXPECT_EQ(displayedColor(widget, {280, 120}), QColor(Qt::blue));

    sendMouseEvent(widget, QEvent::MouseButtonPress, {280, 120}, Qt::RightButton, Qt::RightButton);
    EXPECT_EQ(displayedColor(widget, {280, 120}), QColor(Qt::red));
    sendMouseEvent(widget, QEvent::MouseButtonRelease, {280, 120}, Qt::RightButton, Qt::NoButton);
    EXPECT_EQ(displayedColor(widget, {280, 120}), QColor(Qt::blue));

    widget.showSourcePixelsAt100Percent();
    EXPECT_EQ(displayedColor(widget, {200, 120}), QColor(Qt::red));
    widget.setComparisonDisplayMode(PreviewWidget::ComparisonDisplayMode::Before);
    EXPECT_EQ(displayedColor(widget, {280, 120}), QColor(Qt::red));
    widget.clearComparisonPreview();
    EXPECT_EQ(displayedColor(widget, {40, 120}), QColor(Qt::blue));
}

TEST(PreviewWidgetTest, CropGesturesUpdateDraftAndKeepEditingActive)
{
    PreviewWidget widget;
    widget.resize(400, 300);
    widget.show();
    QImage image(200, 100, QImage::Format_RGB32);
    image.fill(Qt::red);

    widget.beginCropEditing(image, {});

    sendMouseEvent(widget, QEvent::MouseButtonPress, {100, 100}, Qt::LeftButton, Qt::LeftButton);
    sendMouseEvent(widget, QEvent::MouseMove, {350, 280}, Qt::NoButton, Qt::LeftButton);
    sendMouseEvent(widget, QEvent::MouseButtonRelease, {350, 280}, Qt::LeftButton, Qt::NoButton);

    const core::types::NormalizedCrop firstDraft = widget.cropDraft();
    EXPECT_TRUE(widget.isCropEditing());
    EXPECT_NEAR(firstDraft.left, 0.25, 0.001);
    EXPECT_NEAR(firstDraft.top, 0.25, 0.001);
    EXPECT_NEAR(firstDraft.right, 0.875, 0.001);
    EXPECT_DOUBLE_EQ(firstDraft.bottom, 1.0);

    sendMouseEvent(widget, QEvent::MouseButtonPress, {220, 170}, Qt::LeftButton, Qt::LeftButton);
    sendMouseEvent(widget, QEvent::MouseMove, {100, 70}, Qt::NoButton, Qt::LeftButton);
    sendMouseEvent(widget, QEvent::MouseButtonRelease, {100, 70}, Qt::LeftButton, Qt::NoButton);
    EXPECT_TRUE(widget.isCropEditing());
    EXPECT_NE(widget.cropDraft(), firstDraft);
    EXPECT_LT(displayedColor(widget, {390, 150}).red(), 255);
}

TEST(PreviewWidgetTest, CropKeyboardApplyResetAndEscapeRemainGuiOwned)
{
    PreviewWidget widget;
    widget.resize(400, 300);
    widget.show();
    QImage image(200, 100, QImage::Format_RGB32);
    image.fill(Qt::blue);
    widget.beginCropEditing(image, {0.25, 0.25, 0.75, 0.75});

    int applyCount = 0;
    int cancelCount = 0;
    QObject::connect(&widget, &PreviewWidget::cropApplyRequested, [&] { ++applyCount; });
    QObject::connect(&widget, &PreviewWidget::cropEditingCancelled, [&] { ++cancelCount; });

    sendMouseEvent(widget, QEvent::MouseButtonPress, {200, 150}, Qt::LeftButton, Qt::LeftButton);
    sendMouseEvent(widget, QEvent::MouseMove, {390, 245}, Qt::NoButton, Qt::LeftButton);
    sendMouseEvent(widget, QEvent::MouseButtonRelease, {390, 245}, Qt::LeftButton, Qt::NoButton);

    const core::types::NormalizedCrop moved = widget.cropDraft();
    EXPECT_DOUBLE_EQ(moved.left, 0.5);
    EXPECT_DOUBLE_EQ(moved.top, 0.5);
    EXPECT_DOUBLE_EQ(moved.right, 1.0);
    EXPECT_DOUBLE_EQ(moved.bottom, 1.0);

    const QPoint zoomAnchor(200, 150);
    QWheelEvent wheel(QPointF(zoomAnchor),
                      QPointF(widget.mapToGlobal(zoomAnchor)),
                      {},
                      {0, 120},
                      Qt::NoButton,
                      Qt::NoModifier,
                      Qt::NoScrollPhase,
                      false);
    QApplication::sendEvent(&widget, &wheel);
    sendMouseEvent(widget, QEvent::MouseButtonPress, zoomAnchor, Qt::RightButton, Qt::RightButton);
    sendMouseEvent(widget, QEvent::MouseMove, {260, 190}, Qt::NoButton, Qt::RightButton);
    sendMouseEvent(widget, QEvent::MouseButtonRelease, {260, 190}, Qt::RightButton, Qt::NoButton);
    EXPECT_EQ(widget.cropDraft(), moved);

    QKeyEvent enter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
    QApplication::sendEvent(&widget, &enter);
    EXPECT_TRUE(enter.isAccepted());
    EXPECT_EQ(applyCount, 1);
    EXPECT_TRUE(widget.isCropEditing());

    widget.resetCropDraft();
    EXPECT_TRUE(core::types::isFullNormalizedCrop(widget.cropDraft()));

    QKeyEvent escape(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
    QApplication::sendEvent(&widget, &escape);
    EXPECT_TRUE(escape.isAccepted());
    EXPECT_EQ(cancelCount, 1);
    EXPECT_EQ(applyCount, 1);
    EXPECT_TRUE(core::types::isFullNormalizedCrop(widget.cropDraft()));
}

// 목적: GUI projection test의 accepted Final parent 구성
// 입력: role: active Normal 또는 EditableTool
// 출력: nonzero crop origin을 가진 canonical descriptor
core::client::PreviewExactDetailParent cameraParent(core::client::PreviewFrameRole role)
{
    return {{{17}, {1}, {2}, {{3}, {4}}, std::nullopt, role, {5}}, {7, {5001, 4001}, {113, 211, 1001, 701}}};
}

TEST(PreviewWidgetTest, CanonicalMappingRoundTripsNonzeroOriginAndPortrait)
{
    for (const auto region : {core::types::PixelRect{113, 211, 1001, 701}, core::types::PixelRect{211, 113, 701, 1001}})
    {
        const PreviewProjectionMapping mapping{{7, {4001, 6001}, region}, {17.5, 29.5, 350.5, 500.5}};
        for (const QPointF point : {QPointF(region.x, region.y),
                                    QPointF(region.x + region.width, region.y + region.height),
                                    QPointF(region.x + 19.5, region.y + 37.5)})
        {
            const auto roundTrip = mapping.toCanonical(mapping.toWidget(point));
            EXPECT_NEAR(roundTrip.x(), point.x(), 1e-9);
            EXPECT_NEAR(roundTrip.y(), point.y(), 1e-9);
        }
        expectRectNear(mapping.regionTarget(region), mapping.target);
        const auto visible = mapping.visibleRegion(mapping.target);
        ASSERT_TRUE(visible);
        EXPECT_EQ(*visible, core::client::PreviewSourceRegion({0, 0, region.width, region.height}));
    }
    const PreviewProjectionMapping large{{9, {8001, 6001}, {0, 0, 8001, 6001}}, {0, 0, 800, 600}};
    const auto bounded = large.visibleRegion(large.target);
    ASSERT_TRUE(bounded);
    EXPECT_EQ(bounded->width, 4096U);
    EXPECT_EQ(bounded->height, 4096U);
}

TEST(PreviewWidgetTest, CanonicalAspectAndCameraSurviveOddRasterPendingAndPixelReplacement)
{
    PreviewWidget widget;
    widget.resize(800, 600);
    widget.show();
    const auto parent = cameraParent(core::client::PreviewFrameRole::Normal);
    QImage image(315, 219, QImage::Format_RGB32);
    image.fill(Qt::red);
    widget.showPreview(image, parent.projection);
    const auto fitted = widget.presentationImageRect();
    EXPECT_NEAR(fitted.width() / fitted.height(), 1001.0 / 701.0, 1e-9);
    const auto ratio = widget.devicePixelRatioF();
    const QPoint inside = (fitted.center() * ratio).toPoint();
    EXPECT_EQ(displayedColor(widget, inside), QColor(Qt::red));
    const QPoint outside = (QPointF(fitted.center().x(), fitted.top() - 3) * ratio).toPoint();
    EXPECT_NE(displayedColor(widget, outside), QColor(Qt::red));
    widget.zoomIn();
    sendMouseEvent(widget, QEvent::MouseButtonPress, {400, 300}, Qt::LeftButton, Qt::LeftButton);
    sendMouseEvent(widget, QEvent::MouseMove, {440, 320}, Qt::NoButton, Qt::LeftButton);
    sendMouseEvent(widget, QEvent::MouseButtonRelease, {440, 320}, Qt::LeftButton, Qt::NoButton);
    const auto manual = widget.presentationImageRect();
    const auto scale = widget.presentationScale();
    widget.suspendPreview();
    EXPECT_TRUE(widget.pixmap(Qt::ReturnByValue).isNull());
    expectRectNear(widget.presentationImageRect(), manual);
    QImage interactive(63, 45, QImage::Format_RGB32);
    interactive.fill(Qt::blue);
    widget.showPreview(interactive, parent.projection);
    expectRectNear(widget.presentationImageRect(), manual);
    EXPECT_DOUBLE_EQ(widget.presentationScale(), scale);
    widget.replacePreviewPixels(image);
    expectRectNear(widget.presentationImageRect(), manual);
    widget.setPresentationViewport({80, 20, 640, 500});
    const auto drawer = widget.presentationImageRect();
    widget.showPreview(interactive, parent.projection);
    expectRectNear(widget.presentationImageRect(), drawer);
}

TEST(PreviewWidgetTest, CanonicalPhysicalDetailReparentsAfterPendingWithoutCameraReset)
{
    PreviewWidget widget;
    widget.resize(640, 480);
    widget.show();
    ::testing::Test::RecordProperty("devicePixelRatio", QString::number(widget.devicePixelRatioF()).toStdString());
    auto parent = cameraParent(core::client::PreviewFrameRole::Normal);
    QImage image(315, 219, QImage::Format_RGB32);
    image.fill(Qt::red);
    widget.showPreview(image, parent.projection);
    widget.setSourcePixelReference(parent.context.requestId, {1001, 701}, parent);
    core::client::PreviewSourceRegion region;
    int count = 0;
    QObject::connect(&widget, &PreviewWidget::sourceDetailRequested, [&](auto, auto requested) {
        region = requested;
        ++count;
    });
    widget.showSourcePixelsAt100Percent();
    ASSERT_EQ(count, 1);
    EXPECT_DOUBLE_EQ(widget.presentationScale(), 1.0 / widget.devicePixelRatioF());
    const auto target = widget.presentationImageRect();
    auto child = parent.projection;
    child.canonicalRegion = {113 + region.x, 211 + region.y, region.width, region.height};
    QImage detail(static_cast<int>(region.width), static_cast<int>(region.height), QImage::Format_RGB32);
    detail.fill(Qt::green);
    EXPECT_TRUE(widget.acceptsSourceDetail(parent.context.requestId, region, parent, child));
    widget.setSourceDetailPreview(detail, region, child);
    EXPECT_TRUE(widget.hasSourceDetailPreview());
    EXPECT_EQ(displayedColor(widget, (QPointF(320, 240) * widget.devicePixelRatioF()).toPoint()), QColor(Qt::green));
    const auto old = parent;
    widget.suspendPreview();
    EXPECT_TRUE(widget.isSourcePixelProjectionActive());
    EXPECT_FALSE(widget.hasSourceDetailPreview());
    widget.showPreview(image.scaled(63, 45), parent.projection);
    expectRectNear(widget.presentationImageRect(), target);
    EXPECT_EQ(count, 1);
    parent.context.requestId = {18};
    ++parent.context.previewSequence.value;
    parent.context.draftIdentity = core::client::PreviewDraftIdentity{9, 2};
    widget.setSourcePixelReference(parent.context.requestId, {1001, 701}, parent);
    ASSERT_EQ(count, 2);
    EXPECT_FALSE(widget.acceptsSourceDetail(old.context.requestId, region, old, child));
    EXPECT_TRUE(widget.acceptsSourceDetail(parent.context.requestId, region, parent, child));
    widget.setSourceDetailPreview(detail, region, child);
    expectRectNear(widget.presentationImageRect(), target);
    auto wrong = child;
    --wrong.canonicalRegion.x;
    EXPECT_FALSE(widget.acceptsSourceDetail(parent.context.requestId, region, parent, wrong));
    widget.refreshSourcePixelProjection();
    EXPECT_DOUBLE_EQ(widget.presentationScale(), 1.0 / widget.devicePixelRatioF());
}

TEST(PreviewWidgetTest, CropReplacementPreservesPointerDraftAndCameraWhilePixelsArePending)
{
    PreviewWidget widget;
    widget.resize(800, 600);
    widget.show();
    const core::client::PreviewFrameProjection projection{9, {1001, 701}, {0, 0, 1001, 701}};
    QImage image(315, 219, QImage::Format_RGB32);
    image.fill(Qt::red);
    widget.beginCropEditing(image, {0.2, 0.2, 0.8, 0.8}, projection);
    const auto target = widget.presentationImageRect();
    const auto point = [&](double x, double y) {
        return QPointF(target.left() + target.width() * x, target.top() + target.height() * y).toPoint();
    };
    sendMouseEvent(widget, QEvent::MouseButtonPress, point(0.05, 0.05), Qt::LeftButton, Qt::LeftButton);
    sendMouseEvent(widget, QEvent::MouseMove, point(0.3, 0.4), Qt::NoButton, Qt::LeftButton);
    const auto draft = widget.cropDraft();
    widget.suspendPreview(true);
    EXPECT_TRUE(widget.isCropEditing());
    EXPECT_TRUE(widget.pixmap(Qt::ReturnByValue).isNull());
    EXPECT_EQ(widget.cropDraft(), draft);
    expectRectNear(widget.presentationImageRect(), target);
    widget.replaceCropPreviewPixels(image.scaled(63, 45), projection);
    EXPECT_EQ(widget.cropDraft(), draft);
    sendMouseEvent(widget, QEvent::MouseMove, point(0.5, 0.6), Qt::NoButton, Qt::LeftButton);
    sendMouseEvent(widget, QEvent::MouseButtonRelease, point(0.5, 0.6), Qt::LeftButton, Qt::NoButton);
    EXPECT_NEAR(widget.cropDraft().left, 0.05, 0.003);
    EXPECT_NEAR(widget.cropDraft().top, 0.05, 0.003);
    EXPECT_GT(widget.cropDraft().right, 0.49);
    EXPECT_GT(widget.cropDraft().bottom, 0.59);
    widget.zoomIn();
    const auto manual = widget.presentationImageRect();
    widget.replaceCropPreviewPixels(image, projection);
    expectRectNear(widget.presentationImageRect(), manual);
}

TEST(PreviewWidgetTest, InvalidCanonicalProjectionIsHiddenAndBeforeKeepsItsOwnAspect)
{
    PreviewWidget widget;
    widget.resize(800, 600);
    widget.show();
    QImage after(201, 101, QImage::Format_RGB32);
    after.fill(Qt::red);
    const core::client::PreviewFrameProjection projection{5, {1000, 1000}, {0, 0, 1000, 500}};
    widget.showPreview(after, projection);
    QImage before(101, 201, QImage::Format_RGB32);
    before.fill(Qt::green);
    widget.setComparisonProjection(core::client::PreviewFrameProjection{6, {500, 1000}, {0, 0, 500, 1000}});
    widget.setComparisonPreview(before);
    widget.setComparisonDisplayMode(PreviewWidget::ComparisonDisplayMode::Before);
    const auto ratio = widget.devicePixelRatioF();
    EXPECT_EQ(displayedColor(widget, (QPointF(400, 300) * ratio).toPoint()), QColor(Qt::green));
    EXPECT_NE(displayedColor(widget, (QPointF(50, 300) * ratio).toPoint()), QColor(Qt::red));
    auto invalid = projection;
    invalid.projectionId = 0;
    widget.setComparisonProjection(invalid);
    widget.setComparisonPreview(before);
    EXPECT_NE(displayedColor(widget, (QPointF(400, 300) * ratio).toPoint()), QColor(Qt::green));
    widget.showPreview(after, invalid);
    EXPECT_TRUE(widget.pixmap(Qt::ReturnByValue).isNull());
    widget.clearComparisonPreview();
    widget.setComparisonDisplayMode(PreviewWidget::ComparisonDisplayMode::After);
    widget.showPreview(after);
    EXPECT_FALSE(widget.pixmap(Qt::ReturnByValue).isNull());
}

}  // namespace
}  // namespace flexraw::ui::editor
