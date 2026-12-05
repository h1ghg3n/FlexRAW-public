#include <cmath>
#include <numbers>

#include <QApplication>
#include <QCheckBox>
#include <QKeyEvent>
#include <QLineEdit>
#include <QListWidget>
#include <QMouseEvent>
#include <QPushButton>

#include <gtest/gtest.h>

#include "local_mask_overlay.h"
#include "local_mask_panel.h"
#include "preview_widget.h"

namespace flexraw::ui::editor
{
namespace
{

// 목적: 실제 Qt pointer event를 public widget에 전달
// 입력: widget, type, point, buttons: pointer payload
// 출력: public event handler 실행
void pointer(QWidget& widget, QEvent::Type type, QPointF point, Qt::MouseButtons buttons)
{
    const auto button = type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton;
    QMouseEvent event(type, point, point, widget.mapToGlobal(point.toPoint()), button, buttons, Qt::NoModifier);
    QApplication::sendEvent(&widget, &event);
}

TEST(LocalMaskOverlayTest, LinearNonzeroOriginPreservesDragAcrossPendingResizeAndPixelReplacement)
{
    PreviewWidget preview;
    preview.resize(800, 600);
    const core::client::PreviewFrameProjection projection{7, {1000, 800}, {100, 200, 400, 200}};
    QImage image(201, 99, QImage::Format_RGB32);
    image.fill(Qt::black);
    preview.showPreview(image, projection);
    LocalMaskOverlay overlay(preview);
    preview.show();
    QApplication::processEvents();
    RecordProperty("devicePixelRatio", preview.devicePixelRatioF());
    core::types::LocalExposureMask mask;
    mask.id.bytes.back() = 1;
    mask.geometry = core::types::LinearGradientMask{{0.25, 0.375}, {0.45, 0.4}, true};
    overlay.present(projection, mask, true);
    int updates = 0, applies = 0;
    QObject::connect(&overlay, &LocalMaskOverlay::geometryRequested, &overlay, [&](const auto& geometry) {
        ++updates;
        mask.geometry = geometry;
        overlay.present(projection, mask, true);
    });
    QObject::connect(&overlay, &LocalMaskOverlay::applyRequested, &overlay, [&] { ++applies; });
    const auto point = [&](double x, double y) {
        const auto target = preview.presentationImageRect();
        return QPointF(target.left() + (x * 1000 - 100) * target.width() / 400,
                       target.top() + (y * 800 - 200) * target.height() / 200);
    };
    pointer(overlay, QEvent::MouseButtonPress, point(0.25, 0.375), Qt::LeftButton);
    pointer(overlay, QEvent::MouseMove, point(0.3, 0.4), Qt::LeftButton);
    preview.suspendPreview();
    preview.resize(960, 640);
    preview.setPresentationViewport(QRectF(30, 10, 800, 600));
    preview.replacePreviewPixels(image);
    pointer(overlay, QEvent::MouseMove, point(0.35, 0.42), Qt::LeftButton);
    pointer(overlay, QEvent::MouseButtonRelease, point(0.35, 0.42), Qt::NoButton);
    EXPECT_EQ(2, updates);
    EXPECT_EQ(0, applies);
    const auto& linear = std::get<core::types::LinearGradientMask>(mask.geometry);
    EXPECT_NEAR(0.35, linear.start.x, 1e-9);
    EXPECT_NEAR(0.42, linear.start.y, 1e-9);
    EXPECT_TRUE(linear.inverted);
    EXPECT_EQ(core::types::LocalMaskPoint(0.45, 0.4), linear.end);
    EXPECT_EQ(QRectF(preview.rect()), QRectF(overlay.geometry()));
    const auto painted = overlay.grab().toImage();
    EXPECT_FALSE(painted.isNull());
    const auto handle = point(0.35, 0.42) * painted.devicePixelRatio();
    EXPECT_GT(painted.pixelColor(handle.toPoint()).alpha(), 0);
}

TEST(LocalMaskOverlayTest, RadialUsesPixelMetricAndPreservesRotationFeatherAndOtherAxis)
{
    PreviewWidget preview;
    preview.resize(800, 600);
    const core::client::PreviewFrameProjection projection{11, {500, 1000}, {0, 0, 500, 1000}};
    QImage image(101, 203, QImage::Format_RGB32);
    image.fill(Qt::black);
    preview.showPreview(image, projection);
    LocalMaskOverlay overlay(preview);
    preview.show();
    QApplication::processEvents();
    core::types::LocalExposureMask mask;
    mask.id.bytes.back() = 2;
    mask.geometry = core::types::RadialGradientMask{{0.5, 0.5}, 0.2, 0.1, std::numbers::pi / 2, 0.3, true};
    overlay.present(projection, mask, true);
    std::optional<core::types::LocalMaskGeometry> changed;
    QObject::connect(
        &overlay, &LocalMaskOverlay::geometryRequested, &overlay, [&](const auto& value) { changed = value; });
    const auto target = preview.presentationImageRect();
    const auto widgetPoint = [&](double x, double y) {
        return target.topLeft() + QPointF(x * target.width(), y * target.height());
    };
    pointer(overlay, QEvent::MouseButtonPress, widgetPoint(0.3, 0.5), Qt::LeftButton);
    pointer(overlay, QEvent::MouseMove, widgetPoint(0.2, 0.5), Qt::LeftButton);
    pointer(overlay, QEvent::MouseButtonRelease, widgetPoint(0.2, 0.5), Qt::NoButton);
    ASSERT_TRUE(changed.has_value());
    const auto& radial = std::get<core::types::RadialGradientMask>(*changed);
    EXPECT_NEAR(0.15, radial.radiusY, 1e-9);
    EXPECT_DOUBLE_EQ(0.2, radial.radiusX);
    EXPECT_DOUBLE_EQ(std::numbers::pi / 2, radial.rotationRadians);
    EXPECT_DOUBLE_EQ(0.3, radial.feather);
    EXPECT_TRUE(radial.inverted);
    EXPECT_NEAR(0.5, preview.presentationImageRect().width() / preview.presentationImageRect().height(), 1e-9);
    RecordProperty("devicePixelRatio", preview.devicePixelRatioF());
}

TEST(LocalMaskOverlayTest, FeatherBoundaryHandlesRemainReachableWithoutFirstMoveJump)
{
    for (const double initial : {0.0, 1.0})
    {
        PreviewWidget preview;
        preview.resize(800, 600);
        const core::client::PreviewFrameProjection projection{19, {500, 1000}, {0, 0, 500, 1000}};
        QImage image(101, 203, QImage::Format_RGB32);
        image.fill(Qt::black);
        preview.showPreview(image, projection);
        LocalMaskOverlay overlay(preview);
        preview.show();
        QApplication::processEvents();
        core::types::LocalExposureMask mask;
        mask.id.bytes.back() = 3;
        mask.geometry = core::types::RadialGradientMask{{0.5, 0.5}, 0.2, 0.1, 0.0, initial, true};
        overlay.present(projection, mask, true);
        std::vector<core::types::RadialGradientMask> updates;
        QObject::connect(&overlay, &LocalMaskOverlay::geometryRequested, &overlay, [&](const auto& geometry) {
            updates.push_back(std::get<core::types::RadialGradientMask>(geometry));
            mask.geometry = geometry;
            overlay.present(projection, mask, true);
        });
        const auto target = preview.presentationImageRect();
        const auto at = [&](double feather) {
            return target.center() + QPointF(target.width() * 0.2 * (1.0 - feather), -16.0);
        };
        pointer(overlay, QEvent::MouseButtonPress, at(initial), Qt::LeftButton);
        pointer(overlay, QEvent::MouseMove, at(initial), Qt::LeftButton);
        ASSERT_EQ(1U, updates.size());
        EXPECT_NEAR(initial, updates.back().feather, 1e-9);
        const double expected = initial == 0.0 ? 0.25 : 0.75;
        pointer(overlay, QEvent::MouseMove, at(expected), Qt::LeftButton);
        pointer(overlay, QEvent::MouseButtonRelease, at(expected), Qt::NoButton);
        ASSERT_EQ(2U, updates.size());
        EXPECT_NEAR(expected, updates.back().feather, 1e-9);
        EXPECT_DOUBLE_EQ(0.2, updates.back().radiusX);
        EXPECT_DOUBLE_EQ(0.1, updates.back().radiusY);
        EXPECT_DOUBLE_EQ(0.0, updates.back().rotationRadians);
        EXPECT_TRUE(updates.back().inverted);
    }
}

TEST(LocalMaskOverlayTest, RotationHandleUsesClockwisePixelMetricWithoutChangingEllipseParameters)
{
    PreviewWidget preview;
    preview.resize(800, 600);
    const core::client::PreviewFrameProjection projection{23, {500, 1000}, {0, 0, 500, 1000}};
    QImage image(101, 203, QImage::Format_RGB32);
    image.fill(Qt::black);
    preview.showPreview(image, projection);
    LocalMaskOverlay overlay(preview);
    preview.show();
    QApplication::processEvents();
    core::types::LocalExposureMask mask;
    mask.id.bytes.back() = 4;
    mask.geometry = core::types::RadialGradientMask{{0.5, 0.5}, 0.2, 0.1, 0.0, 0.4, true};
    overlay.present(projection, mask, true);
    std::optional<core::types::LocalMaskGeometry> result;
    QObject::connect(
        &overlay, &LocalMaskOverlay::geometryRequested, &overlay, [&](const auto& geometry) { result = geometry; });
    const auto target = preview.presentationImageRect();
    const double distance = target.width() * 0.2 + 24.0;
    pointer(overlay, QEvent::MouseButtonPress, target.center() + QPointF(distance, 0), Qt::LeftButton);
    pointer(overlay, QEvent::MouseMove, target.center() + QPointF(0, distance), Qt::LeftButton);
    pointer(overlay, QEvent::MouseButtonRelease, target.center() + QPointF(0, distance), Qt::NoButton);
    ASSERT_TRUE(result);
    const auto& radial = std::get<core::types::RadialGradientMask>(*result);
    EXPECT_NEAR(std::numbers::pi / 2.0, radial.rotationRadians, 1e-9);
    EXPECT_DOUBLE_EQ(0.2, radial.radiusX);
    EXPECT_DOUBLE_EQ(0.1, radial.radiusY);
    EXPECT_DOUBLE_EQ(0.4, radial.feather);
    EXPECT_TRUE(radial.inverted);
}

TEST(LocalMaskPanelTest, SnapshotPresentationHasNoCommandEchoAndExposureHasNoProductCap)
{
    LocalMaskPanel panel;
    core::client::EditorSnapshot snapshot;
    core::types::LocalExposureMask mask;
    mask.id.bytes.back() = 1;
    snapshot.sourceFixedLocalMasks.masks.push_back(mask);
    int commands = 0;
    QObject::connect(&panel, &LocalMaskPanel::selectionRequested, &panel, [&](auto) { ++commands; });
    QObject::connect(&panel, &LocalMaskPanel::enabledRequested, &panel, [&](bool) { ++commands; });
    panel.present(snapshot, mask.id, {true, true, true, true, false});
    panel.present(snapshot, mask.id, {true, true, false, false, false});
    EXPECT_EQ(0, commands);
    EXPECT_EQ(1, panel.findChild<QListWidget*>(QStringLiteral("localMaskList"))->count());
    auto* value = panel.findChild<QLineEdit*>(QStringLiteral("localMaskExposure"));
    value->setText(QStringLiteral("100.25"));
    ASSERT_TRUE(panel.exposureValue());
    EXPECT_FLOAT_EQ(100.25F, *panel.exposureValue());
    value->setText(QStringLiteral("nan"));
    EXPECT_FALSE(panel.exposureValue());
    value->setText(QStringLiteral("1e100"));
    EXPECT_FALSE(panel.exposureValue());
}

}  // namespace
}  // namespace flexraw::ui::editor
