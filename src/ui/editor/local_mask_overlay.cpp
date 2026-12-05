#include "local_mask_overlay.h"

#include <algorithm>
#include <cmath>

#include <QEvent>
#include <QKeyEvent>
#include <QLineF>
#include <QMouseEvent>
#include <QPainter>
#include <QTransform>

#include "preview_camera_projection.h"
#include "preview_widget.h"

namespace flexraw::ui::editor
{

LocalMaskOverlay::LocalMaskOverlay(PreviewWidget& preview) : QWidget(&preview), m_preview(&preview)
{
    setObjectName(QStringLiteral("localMaskOverlay"));
    setFocusPolicy(Qt::StrongFocus);
    setAttribute(Qt::WA_TranslucentBackground);
    setGeometry(preview.rect());
    preview.installEventFilter(this);
    connect(&preview, &PreviewWidget::presentationGeometryChanged, this, qOverload<>(&QWidget::update));
}

void LocalMaskOverlay::present(std::optional<core::client::PreviewFrameProjection> projection,
                               std::optional<core::types::LocalExposureMask> mask,
                               bool editable)
{
    if (projection && !isDisplayableProjection(*projection))
        projection.reset();
    if (!editable || projection != m_projection || !mask || !m_mask || mask->id != m_mask->id)
        m_handle = Handle::None;
    m_projection = projection;
    m_mask = mask;
    m_editable = editable;
    setAttribute(Qt::WA_TransparentForMouseEvents, !editable);
    update();
}

bool LocalMaskOverlay::eventFilter(QObject* watched, QEvent* event)
{
    if (watched == m_preview && event->type() == QEvent::Resize)
        setGeometry(m_preview->rect());
    return QWidget::eventFilter(watched, event);
}

QPointF LocalMaskOverlay::toWidget(const QPointF& point) const
{
    return PreviewProjectionMapping{*m_projection, m_preview->presentationImageRect()}.toWidget(point);
}

QPointF LocalMaskOverlay::toCanonical(const QPointF& point) const
{
    return PreviewProjectionMapping{*m_projection, m_preview->presentationImageRect()}.toCanonical(point);
}

QPointF LocalMaskOverlay::handlePoint(Handle handle) const
{
    const auto& full = m_projection->canonicalFullGeometry;
    if (const auto* linear = std::get_if<core::types::LinearGradientMask>(&m_mask->geometry))
    {
        const auto& anchor = handle == Handle::Start ? linear->start : linear->end;
        return toWidget({anchor.x * full.width, anchor.y * full.height});
    }
    const auto& radial = std::get<core::types::RadialGradientMask>(m_mask->geometry);
    const QPointF center(radial.center.x * full.width, radial.center.y * full.height);
    const double c = std::cos(radial.rotationRadians), s = std::sin(radial.rotationRadians);
    if (handle == Handle::Center)
        return toWidget(center);
    if (handle == Handle::RadiusY)
        return toWidget(center + QPointF(-s, c) * (radial.radiusY * full.height));
    const auto outer = toWidget(center + QPointF(c, s) * (radial.radiusX * full.width));
    if (handle == Handle::RadiusX)
        return outer;
    if (handle == Handle::Feather)
        return toWidget(center + QPointF(c, s) * (radial.radiusX * full.width * (1.0 - radial.feather))) +
               featherOffset();
    return outer + QPointF(c, s) * 24.0;
}

QPointF LocalMaskOverlay::featherOffset() const
{
    const auto& radial = std::get<core::types::RadialGradientMask>(m_mask->geometry);
    const auto& full = m_projection->canonicalFullGeometry;
    const QPointF center(radial.center.x * full.width, radial.center.y * full.height);
    const QPointF perpendicular(std::sin(radial.rotationRadians), -std::cos(radial.rotationRadians));
    const auto direction = toWidget(center + perpendicular) - toWidget(center);
    const double length = std::hypot(direction.x(), direction.y());
    return length > 0.0 ? direction * (16.0 / length) : QPointF{};
}

LocalMaskOverlay::Handle LocalMaskOverlay::handleAt(const QPointF& point) const
{
    const auto hit = [this, point](Handle handle) { return QLineF(point, handlePoint(handle)).length() <= 7.0; };
    if (std::holds_alternative<core::types::LinearGradientMask>(m_mask->geometry))
    {
        if (hit(Handle::Start))
            return Handle::Start;
        if (hit(Handle::End))
            return Handle::End;
    }
    else
    {
        for (auto handle : {Handle::RadiusX, Handle::RadiusY, Handle::Rotation, Handle::Center, Handle::Feather})
            if (hit(handle))
                return handle;
    }
    return Handle::None;
}

core::types::LocalMaskGeometry LocalMaskOverlay::draggedGeometry(const QPointF& point) const
{
    const auto& full = m_projection->canonicalFullGeometry;
    auto geometry = m_dragStartGeometry;
    if (auto* linear = std::get_if<core::types::LinearGradientMask>(&geometry))
    {
        auto& anchor = m_handle == Handle::Start ? linear->start : linear->end;
        anchor = {point.x() / full.width, point.y() / full.height};
        return geometry;
    }
    auto& radial = std::get<core::types::RadialGradientMask>(geometry);
    if (m_handle == Handle::Center)
    {
        const auto delta = point - m_dragStartPoint;
        radial.center.x += delta.x() / full.width;
        radial.center.y += delta.y() / full.height;
        return geometry;
    }
    const QPointF delta = point - QPointF(radial.center.x * full.width, radial.center.y * full.height);
    const double c = std::cos(radial.rotationRadians), s = std::sin(radial.rotationRadians);
    if (m_handle == Handle::Rotation)
        radial.rotationRadians = std::atan2(delta.y(), delta.x());
    else if (m_handle == Handle::RadiusX)
        radial.radiusX = std::max(1.0e-9, std::abs(delta.x() * c + delta.y() * s) / full.width);
    else if (m_handle == Handle::RadiusY)
        radial.radiusY = std::max(1.0e-9, std::abs(-delta.x() * s + delta.y() * c) / full.height);
    else if (m_handle == Handle::Feather)
        radial.feather =
            std::clamp(1.0 - std::abs(delta.x() * c + delta.y() * s) / (radial.radiusX * full.width), 0.0, 1.0);
    return geometry;
}

void LocalMaskOverlay::paintEvent(QPaintEvent*)
{
    if (!m_projection || !m_mask || m_preview->presentationImageRect().isEmpty())
        return;
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(QPen(palette().color(QPalette::Highlight), 2));
    painter.setBrush(Qt::white);
    if (std::holds_alternative<core::types::LinearGradientMask>(m_mask->geometry))
    {
        const auto start = handlePoint(Handle::Start), end = handlePoint(Handle::End);
        painter.drawLine(start, end);
        painter.drawEllipse(start, 5, 5);
        painter.drawEllipse(end, 5, 5);
        return;
    }
    const auto& radial = std::get<core::types::RadialGradientMask>(m_mask->geometry);
    const auto center = handlePoint(Handle::Center);
    const auto x = handlePoint(Handle::RadiusX) - center, y = handlePoint(Handle::RadiusY) - center;
    painter.save();
    painter.setBrush(Qt::NoBrush);
    painter.setTransform(QTransform(x.x(), x.y(), y.x(), y.y(), center.x(), center.y()));
    // camera scale을 transform에 포함하므로 pen 두께는 device space에 고정합니다.
    QPen pen = painter.pen();
    pen.setCosmetic(true);
    painter.setPen(pen);
    painter.drawEllipse(QPointF(0, 0), 1, 1);
    painter.drawEllipse(QPointF(0, 0), 1.0 - radial.feather, 1.0 - radial.feather);
    painter.restore();
    painter.drawLine(handlePoint(Handle::RadiusX), handlePoint(Handle::Rotation));
    for (auto handle : {Handle::Center, Handle::RadiusX, Handle::RadiusY, Handle::Rotation, Handle::Feather})
        painter.drawEllipse(handlePoint(handle), 5, 5);
}

void LocalMaskOverlay::mousePressEvent(QMouseEvent* event)
{
    if (m_editable && m_projection && m_mask && !m_preview->presentationImageRect().isEmpty() &&
        event->button() == Qt::LeftButton)
    {
        m_handle = handleAt(event->position());
        if (m_handle != Handle::None)
        {
            m_dragStartPoint =
                toCanonical(event->position() - (m_handle == Handle::Feather ? featherOffset() : QPointF{}));
            m_dragStartGeometry = m_mask->geometry;
            setFocus();
            event->accept();
            return;
        }
    }
    event->ignore();
}

void LocalMaskOverlay::mouseMoveEvent(QMouseEvent* event)
{
    if (m_editable && m_projection && m_mask && m_handle != Handle::None && (event->buttons() & Qt::LeftButton))
    {
        const auto geometry = draggedGeometry(
            toCanonical(event->position() - (m_handle == Handle::Feather ? featherOffset() : QPointF{})));
        if (core::types::isValidLocalMaskGeometry(geometry))
            emit geometryRequested(geometry);
        event->accept();
        return;
    }
    event->ignore();
}

void LocalMaskOverlay::mouseReleaseEvent(QMouseEvent* event)
{
    if (event->button() == Qt::LeftButton && m_handle != Handle::None)
    {
        m_handle = Handle::None;
        event->accept();
        return;
    }
    event->ignore();
}

void LocalMaskOverlay::keyPressEvent(QKeyEvent* event)
{
    if (m_editable && (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter))
        emit applyRequested();
    else if (m_editable && event->key() == Qt::Key_Escape)
        emit cancelRequested();
    else
    {
        event->ignore();
        return;
    }
    event->accept();
}

}  // namespace flexraw::ui::editor
