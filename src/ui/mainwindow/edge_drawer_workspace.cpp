#include "edge_drawer_workspace.h"

#include <algorithm>
#include <cmath>

#include <QAbstractScrollArea>
#include <QApplication>
#include <QEvent>
#include <QHoverEvent>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPainterPathStroker>
#include <QRegion>
#include <QResizeEvent>
#include <QScrollBar>
#include <QSplitter>
#include <QToolButton>
#include <QVariantAnimation>

#include "preview_widget.h"

namespace flexraw::ui::mainwindow
{
namespace
{
constexpr int DefaultCatalogWidth = 280;
constexpr int DefaultAdjustmentsWidth = 280;
constexpr int MinimumOverlayWidth = 120;
constexpr int MaximumCatalogWidth = 360;
constexpr int MaximumAdjustmentsWidth = 320;
constexpr int PullTabWidth = 104;
constexpr int PullTabHeight = 30;
constexpr int PullTabBoundaryLineOffset = 1;
constexpr int DrawerAnimationDurationMs = 180;
constexpr int ProjectionAnimationLagMs = 30;
constexpr int MinimumDragDistance = 4;
constexpr auto DrawerBaseViewportMarginsProperty = "flexrawDrawerBaseViewportMargins";
constexpr auto DrawerTopOverlapProperty = "flexrawDrawerTopOverlap";

class DrawerScrollAreaAccess final : public QAbstractScrollArea
{
public:
    // 목적: Qt protected viewportMargins를 drawer presentation helper에 읽기 전용으로 노출
    // 입력: scrollArea: 실제 QAbstractScrollArea instance
    // 출력: drawer 보정 전 viewport margin
    [[nodiscard]] static QMargins margins(const QAbstractScrollArea& scrollArea)
    {
        const auto getter =
            static_cast<QMargins (QAbstractScrollArea::*)() const>(&DrawerScrollAreaAccess::viewportMargins);
        return (scrollArea.*getter)();
    }

    // 목적: Qt protected setViewportMargins를 실제 scroll area instance에 적용
    // 입력: scrollArea: 대상, margins: drawer occlusion을 포함한 viewport margin
    // 출력: QAbstractScrollArea viewport와 scroll range 갱신
    static void setMargins(QAbstractScrollArea& scrollArea, const QMargins& margins)
    {
        const auto setter =
            static_cast<void (QAbstractScrollArea::*)(const QMargins&)>(&DrawerScrollAreaAccess::setViewportMargins);
        (scrollArea.*setter)(margins);
    }
};

// 목적: drawer 이동 거리에서 사용하는 viewport 비례 snap threshold 계산
// 입력: drawerTravel: drawer가 이동할 전체 pixel 거리
// 출력: 48~120px 범위로 제한한 10% threshold
[[nodiscard]] int drawerSnapDistance(int drawerTravel)
{
    return std::clamp(qRound(drawerTravel * 0.10), 48, 120);
}

// 목적: drawer mask로 가려진 edge를 내부 scroll viewport 계산에서도 제외
// 입력: surface: drawer surface, hiddenTop/hiddenBottom: surface 기준 가려진 pixel 높이
// 출력: 각 scroll area가 실제 노출 높이에 맞는 scroll range를 사용
void applyDrawerScrollOcclusion(QWidget* surface, int hiddenTop, int hiddenBottom)
{
    const QList<QAbstractScrollArea*> scrollAreas = surface->findChildren<QAbstractScrollArea*>();
    for (QAbstractScrollArea* scrollArea : scrollAreas)
    {
        const QVariant storedMargins = scrollArea->property(DrawerBaseViewportMarginsProperty);
        const QMargins baseMargins =
            storedMargins.isValid() ? storedMargins.value<QMargins>() : DrawerScrollAreaAccess::margins(*scrollArea);
        if (!storedMargins.isValid())
        {
            scrollArea->setProperty(DrawerBaseViewportMarginsProperty, QVariant::fromValue(baseMargins));
        }

        const QRect areaGeometry(scrollArea->mapTo(surface, QPoint()), scrollArea->size());
        const int topOverlap = std::clamp(hiddenTop - areaGeometry.top(), 0, areaGeometry.height());
        const int hiddenBottomStart = surface->height() - hiddenBottom;
        const int bottomOverlap = std::clamp(areaGeometry.bottom() + 1 - hiddenBottomStart, 0, areaGeometry.height());
        const int previousTopOverlap = scrollArea->property(DrawerTopOverlapProperty).toInt();
        const int previousScrollValue = scrollArea->verticalScrollBar()->value();
        DrawerScrollAreaAccess::setMargins(*scrollArea,
                                           {baseMargins.left(),
                                            baseMargins.top() + topOverlap,
                                            baseMargins.right(),
                                            baseMargins.bottom() + bottomOverlap});
        scrollArea->verticalScrollBar()->setValue(previousScrollValue + topOverlap - previousTopOverlap);
        scrollArea->setProperty(DrawerTopOverlapProperty, topOverlap);
    }
}

enum class PullTabEdge
{
    Top,
    Bottom,
};

// 목적: paint와 input mask가 공유하는 rounded trapezoid Pull Tab path 생성
// 입력: edge: drawer와 맞닿는 위·아래 edge, size: Pull Tab bounds
// 출력: 해당 edge 방향으로 정렬된 rounded trapezoid path
[[nodiscard]] QPainterPath pullTabPath(PullTabEdge edge, const QSizeF& size)
{
    const qreal width = size.width();
    const qreal height = size.height();
    QPainterPath path;
    path.moveTo(7.0, 1.0);
    path.lineTo(width - 7.0, 1.0);
    path.quadTo(width - 2.0, 1.0, width - 4.5, 8.0);
    path.lineTo(width - 11.0, height - 7.0);
    path.quadTo(width - 13.0, height - 2.0, width - 22.0, height - 2.0);
    path.lineTo(22.0, height - 2.0);
    path.quadTo(13.0, height - 2.0, 11.0, height - 7.0);
    path.lineTo(4.5, 8.0);
    path.quadTo(2.0, 1.0, 7.0, 1.0);
    if (edge == PullTabEdge::Bottom)
    {
        QTransform mirror;
        mirror.translate(0.0, height);
        mirror.scale(1.0, -1.0);
        path = mirror.map(path);
    }
    return path;
}

class DrawerPullTab final : public QToolButton
{
public:
    // 목적: edge hover와 focus에서만 그려지는 drawer Pull Tab 초기화
    // 입력: edge: 화면에 고정할 위·아래 edge, parent: Qt 부모 widget
    // 출력: text 없는 고정 크기 Pull Tab control
    explicit DrawerPullTab(PullTabEdge edge, QWidget* parent) : QToolButton(parent), m_edge(edge)
    {
        setAutoRaise(true);
        setCursor(Qt::PointingHandCursor);
        setFixedSize(PullTabWidth, PullTabHeight);
        setMouseTracking(true);
        setAttribute(Qt::WA_Hover);
        setProperty("pullTabRevealed", false);
        const QPainterPath path = pullTabPath(m_edge, QSizeF(PullTabWidth, PullTabHeight));
        QPainterPathStroker maskStroker;
        maskStroker.setWidth(2.0);
        maskStroker.setCapStyle(Qt::RoundCap);
        maskStroker.setJoinStyle(Qt::RoundJoin);
        const QPainterPath maskPath = path.united(maskStroker.createStroke(path));
        setMask(QRegion(maskPath.toFillPolygon().toPolygon()));
    }

    // 목적: 현재 drawer action 방향을 chevron에 반영
    // 입력: direction: Qt 위·아래 화살표 방향
    // 출력: 다음 paint에서 새 방향 표시
    void setArrowDirection(Qt::ArrowType direction)
    {
        if (m_arrowDirection == direction)
        {
            return;
        }
        m_arrowDirection = direction;
        update();
    }

    // 목적: drag 또는 animation 중 pointer 위치와 무관하게 Pull Tab 표시 유지
    // 입력: forced: 강제 표시 여부
    // 출력: reveal property와 paint 상태 갱신
    void setForcedVisible(bool forced)
    {
        if (m_forcedVisible == forced)
        {
            return;
        }
        m_forcedVisible = forced;
        syncRevealState();
    }

    // 목적: masked tab 밖의 비차단 reveal zone 접근 상태를 표시 상태에 반영
    // 입력: near: pointer가 tab 외접 reveal zone 안에 있으면 true
    // 출력: Preview input mask는 유지하고 Pull Tab paint 상태만 갱신
    void setRevealZoneNear(bool near)
    {
        if (m_revealZoneNear == near)
        {
            return;
        }
        m_revealZoneNear = near;
        syncRevealState();
    }

protected:
    // 목적: hover·focus lifecycle을 Pull Tab reveal 상태에 투영
    // 입력: event: enter/leave/focus/down 상태를 포함한 widget event
    // 출력: base event 결과와 갱신된 reveal 상태
    bool event(QEvent* event) override
    {
        if (event->type() == QEvent::Enter)
        {
            m_pointerNear = true;
        }
        else if (event->type() == QEvent::Leave)
        {
            m_pointerNear = false;
        }
        const bool result = QToolButton::event(event);
        if (event->type() == QEvent::Enter || event->type() == QEvent::Leave || event->type() == QEvent::FocusIn ||
            event->type() == QEvent::FocusOut || event->type() == QEvent::MouseButtonPress ||
            event->type() == QEvent::MouseButtonRelease)
        {
            syncRevealState();
        }
        return result;
    }

    // 목적: rounded trapezoid surface와 현재 action 방향 chevron 그리기
    // 입력: event: Pull Tab paint event
    // 출력: reveal 상태일 때만 palette 기반 Pull Tab 표시
    void paintEvent(QPaintEvent* event) override
    {
        Q_UNUSED(event);
        if (!m_revealed)
        {
            return;
        }

        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        const QPainterPath path = pullTabPath(m_edge, rect().size());

        QColor surface = palette().color(QPalette::Button);
        surface.setAlpha(232);
        const QColor outline = hasFocus() ? palette().color(QPalette::Highlight) : palette().color(QPalette::Mid);
        painter.setBrush(surface);
        painter.setPen(QPen(outline, hasFocus() ? 2.0 : 1.0));
        painter.drawPath(path);

        const QPointF center = rect().center();
        QPainterPath chevron;
        if (m_arrowDirection == Qt::UpArrow)
        {
            chevron.moveTo(center.x() - 6.0, center.y() + 3.0);
            chevron.lineTo(center.x(), center.y() - 3.0);
            chevron.lineTo(center.x() + 6.0, center.y() + 3.0);
        }
        else
        {
            chevron.moveTo(center.x() - 6.0, center.y() - 3.0);
            chevron.lineTo(center.x(), center.y() + 3.0);
            chevron.lineTo(center.x() + 6.0, center.y() - 3.0);
        }
        painter.setBrush(Qt::NoBrush);
        painter.setPen(QPen(palette().color(QPalette::ButtonText), 2.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        painter.drawPath(chevron);
    }

private:
    // 목적: pointer·focus·drag 상태를 단일 reveal property와 repaint로 동기화
    // 입력: 없음
    // 출력: visual reveal과 test-visible property 갱신
    void syncRevealState()
    {
        const bool revealed = m_pointerNear || m_revealZoneNear || hasFocus() || isDown() || m_forcedVisible;
        if (m_revealed == revealed)
        {
            return;
        }
        m_revealed = revealed;
        setProperty("pullTabRevealed", revealed);
        update();
    }

    PullTabEdge m_edge;
    Qt::ArrowType m_arrowDirection{Qt::DownArrow};
    bool m_pointerNear{false};
    bool m_revealZoneNear{false};
    bool m_forcedVisible{false};
    bool m_revealed{false};
};

// 목적: 현재 canvas에서 overlay가 Preview를 과도하게 가리지 않는 panel 너비 계산
// 입력: preferred/minimum/maximum: 요청 범위, canvasWidth: 전체 workspace 너비
// 출력: canvas 절반 이하로 clamp된 양수 너비
[[nodiscard]] int constrainedOverlayWidth(int preferred, int minimum, int maximum, int canvasWidth)
{
    const int available = std::max(1, canvasWidth / 2);
    const int lower = std::min(minimum, available);
    return std::clamp(preferred, lower, std::min(maximum, available));
}
}  // namespace

// 목적: 기존 Docked layout과 opt-in Edge Drawer presentation을 같은 Qt workspace에 구성
// 입력: panel/mode: 초기 구성, previewWidget: camera 대상, reduceMotionAndEffects: animation 감소
// 출력: Docked splitter 또는 full-bleed Preview overlay가 활성화된 workspace
EdgeDrawerWorkspace::EdgeDrawerWorkspace(QWidget* const catalogSurface,
                                         QWidget* const editorSurface,
                                         QWidget* const adjustmentsSurface,
                                         settings::WorkspaceLayoutMode mode,
                                         editor::PreviewWidget* const previewWidget,
                                         bool reduceMotionAndEffects,
                                         QWidget* parent)
    : QWidget(parent),
      m_catalogSurface(catalogSurface),
      m_editorSurface(editorSurface),
      m_adjustmentsSurface(adjustmentsSurface),
      m_previewWidget(previewWidget),
      m_dockedSplitter(new QSplitter(Qt::Horizontal, this)),
      m_edgeDrawerPage(new QWidget(this)),
      m_catalogDrawerToggleButton(new DrawerPullTab(PullTabEdge::Top, m_edgeDrawerPage)),
      m_adjustmentsDrawerToggleButton(new DrawerPullTab(PullTabEdge::Bottom, m_edgeDrawerPage)),
      m_catalogAnimation(new QVariantAnimation(this)),
      m_adjustmentsAnimation(new QVariantAnimation(this)),
      m_cropContextAnimation(new QVariantAnimation(this)),
      m_reduceMotionAndEffects(reduceMotionAndEffects),
      m_catalogAutoFillBackground(catalogSurface->autoFillBackground()),
      m_adjustmentsAutoFillBackground(adjustmentsSurface->autoFillBackground())
{
    setObjectName(QStringLiteral("edgeDrawerWorkspace"));
    m_dockedSplitter->setObjectName(QStringLiteral("workspaceSplitter"));
    m_dockedSplitter->setHandleWidth(5);
    m_dockedSplitter->setStyleSheet(
        QStringLiteral("QSplitter#workspaceSplitter::handle:horizontal { background: palette(mid); margin: 0 2px; }"));
    m_edgeDrawerPage->setObjectName(QStringLiteral("edgeDrawerPage"));
    m_edgeDrawerPage->setAttribute(Qt::WA_Hover);
    m_edgeDrawerPage->installEventFilter(this);
    m_catalogDrawerToggleButton->setObjectName(QStringLiteral("catalogDrawerToggleButton"));
    m_catalogDrawerToggleButton->setAutoRaise(true);
    m_catalogDrawerToggleButton->setFocusPolicy(Qt::TabFocus);
    m_catalogDrawerToggleButton->setAccessibleDescription(
        tr("Press Enter or Space to toggle. Press Escape to close an open drawer."));
    m_catalogDrawerToggleButton->installEventFilter(this);
    m_adjustmentsDrawerToggleButton->setObjectName(QStringLiteral("adjustmentsDrawerToggleButton"));
    m_adjustmentsDrawerToggleButton->setAutoRaise(true);
    m_adjustmentsDrawerToggleButton->setFocusPolicy(Qt::TabFocus);
    m_adjustmentsDrawerToggleButton->setAccessibleDescription(
        tr("Press Enter or Space to toggle. Press Escape to close an open drawer."));
    m_adjustmentsDrawerToggleButton->installEventFilter(this);
    m_catalogAnimation->setEasingCurve(QEasingCurve::OutCubic);
    m_adjustmentsAnimation->setEasingCurve(QEasingCurve::OutCubic);
    m_cropContextAnimation->setEasingCurve(QEasingCurve::OutCubic);
    connect(m_catalogAnimation, &QVariantAnimation::valueChanged, this, [this](const QVariant& value) {
        m_catalogDrawerProgress = value.toReal();
        layoutEdgeDrawerChildren();
    });
    connect(m_catalogAnimation, &QVariantAnimation::finished, this, [this] {
        m_catalogDrawerProgress = catalogDrawerTargetOpen() ? 0.0 : 1.0;
        layoutEdgeDrawerChildren();
        emit catalogDrawerSettled(catalogDrawerTargetOpen());
        emit drawerStateChanged();
    });
    connect(m_catalogDrawerToggleButton, &QToolButton::clicked, this, [this] {
        m_lastActiveDrawer = settings::WorkspaceDrawer::Catalog;
        setCatalogDrawerOpen(!m_catalogDrawerOpen);
    });
    connect(m_adjustmentsAnimation, &QVariantAnimation::valueChanged, this, [this](const QVariant& value) {
        m_adjustmentsDrawerProgress = value.toReal();
        layoutEdgeDrawerChildren();
    });
    connect(m_adjustmentsAnimation, &QVariantAnimation::finished, this, [this] {
        m_adjustmentsDrawerProgress = adjustmentsDrawerTargetOpen() ? 0.0 : 1.0;
        layoutEdgeDrawerChildren();
        emit adjustmentsDrawerSettled(adjustmentsDrawerTargetOpen());
        emit drawerStateChanged();
    });
    connect(m_adjustmentsDrawerToggleButton, &QToolButton::clicked, this, [this] {
        m_lastActiveDrawer = settings::WorkspaceDrawer::Adjustments;
        setAdjustmentsDrawerOpen(!m_adjustmentsDrawerOpen);
    });
    connect(m_cropContextAnimation, &QVariantAnimation::valueChanged, this, [this](const QVariant& value) {
        m_cropContextProgress = value.toReal();
        layoutCropContextStrip();
    });
    connect(m_cropContextAnimation, &QVariantAnimation::finished, this, [this] {
        m_cropContextProgress = cropContextStripTargetOpen() ? 0.0 : 1.0;
        layoutCropContextStrip();
        if (!cropContextStripTargetOpen() && m_cropContextStrip != nullptr)
        {
            m_cropContextStrip->hide();
        }
        emit cropContextStripSettled(cropContextStripTargetOpen());
    });
    connect(m_dockedSplitter, &QSplitter::splitterMoved, this, [this] {
        if (m_dockedSplitter->count() == 3)
        {
            m_dockedSizes = m_dockedSplitter->sizes();
        }
    });
    if (m_previewWidget != nullptr)
    {
        connect(m_previewWidget, &editor::PreviewWidget::viewportSizeChanged, this, [this] {
            layoutCropContextStrip();
            if (m_layoutMode == settings::WorkspaceLayoutMode::Docked ||
                (!m_catalogDragActive && !m_adjustmentsDragActive))
            {
                updatePreviewProjection(false);
            }
        });
    }
    setLayoutMode(mode);
}

// 목적: 기존 widget state를 보존하며 Docked와 Edge Drawer presentation 전환
// 입력: mode: 적용할 workspace layout
// 출력: child ownership과 geometry가 선택한 mode로 갱신
void EdgeDrawerWorkspace::setLayoutMode(settings::WorkspaceLayoutMode mode)
{
    if (mode == m_layoutMode && ((mode == settings::WorkspaceLayoutMode::Docked && m_dockedSplitter->isVisible()) ||
                                 (mode == settings::WorkspaceLayoutMode::EdgeDrawer && m_edgeDrawerPage->isVisible())))
    {
        return;
    }
    m_layoutMode = mode;
    if (mode == settings::WorkspaceLayoutMode::EdgeDrawer)
    {
        activateEdgeDrawerLayout();
    }
    else
    {
        activateDockedLayout();
    }
}

// 목적: 현재 workspace presentation mode 조회
// 입력: 없음
// 출력: Docked 또는 EdgeDrawer
settings::WorkspaceLayoutMode EdgeDrawerWorkspace::layoutMode() const noexcept
{
    return m_layoutMode;
}

// 목적: Edge Drawer mode의 Catalog terminal state 전환
// 입력: open: true이면 좌측 overlay 표시, false이면 위쪽으로 수납
// 출력: Product state 변경 없이 Catalog geometry와 손잡이 갱신
void EdgeDrawerWorkspace::setCatalogDrawerOpen(bool open)
{
    const qreal targetProgress = open && !m_distractionFree ? 0.0 : 1.0;
    if (m_catalogDrawerOpen == open && qFuzzyCompare(m_catalogDrawerProgress + 1.0, targetProgress + 1.0) &&
        m_catalogAnimation->state() == QAbstractAnimation::Stopped)
    {
        return;
    }
    m_catalogDrawerOpen = open;
    if (m_layoutMode == settings::WorkspaceLayoutMode::EdgeDrawer)
    {
        animateCatalogDrawerToTarget();
        return;
    }
    m_catalogDrawerProgress = targetProgress;
}

// 목적: 현재 Catalog drawer terminal state 조회
// 입력: 없음
// 출력: Catalog overlay가 열린 상태면 true
bool EdgeDrawerWorkspace::isCatalogDrawerOpen() const noexcept
{
    return catalogDrawerTargetOpen();
}

// 목적: Edge Drawer mode의 Adjustments terminal state 전환
// 입력: open: true이면 우측 overlay 표시, false이면 아래쪽으로 수납
// 출력: Product state 변경 없이 Adjustments geometry와 손잡이 갱신
void EdgeDrawerWorkspace::setAdjustmentsDrawerOpen(bool open)
{
    const qreal targetProgress = open && !m_distractionFree ? 0.0 : 1.0;
    if (m_adjustmentsDrawerOpen == open && qFuzzyCompare(m_adjustmentsDrawerProgress + 1.0, targetProgress + 1.0) &&
        m_adjustmentsAnimation->state() == QAbstractAnimation::Stopped)
    {
        return;
    }
    m_adjustmentsDrawerOpen = open;
    if (m_layoutMode == settings::WorkspaceLayoutMode::EdgeDrawer)
    {
        animateAdjustmentsDrawerToTarget();
        return;
    }
    m_adjustmentsDrawerProgress = targetProgress;
}

// 목적: 현재 Adjustments drawer terminal state 조회
// 입력: 없음
// 출력: Adjustments overlay가 열린 상태면 true
bool EdgeDrawerWorkspace::isAdjustmentsDrawerOpen() const noexcept
{
    return adjustmentsDrawerTargetOpen();
}

// 목적: drawer와 camera transition의 animation 사용 여부 전환
// 입력: reduce: true이면 진행 중 animation을 terminal로 즉시 완료
// 출력: 이후 snap과 projection에 즉시 또는 animated path 적용
void EdgeDrawerWorkspace::setReduceMotionAndEffects(bool reduce)
{
    if (m_reduceMotionAndEffects == reduce)
    {
        return;
    }
    m_reduceMotionAndEffects = reduce;
    if (reduce && m_catalogAnimation->state() != QAbstractAnimation::Stopped)
    {
        m_catalogAnimation->stop();
        m_catalogDrawerProgress = catalogDrawerTargetOpen() ? 0.0 : 1.0;
        layoutEdgeDrawerChildren();
        updatePreviewProjection(false);
        emit catalogDrawerSettled(catalogDrawerTargetOpen());
    }
    if (reduce && m_adjustmentsAnimation->state() != QAbstractAnimation::Stopped)
    {
        m_adjustmentsAnimation->stop();
        m_adjustmentsDrawerProgress = adjustmentsDrawerTargetOpen() ? 0.0 : 1.0;
        layoutEdgeDrawerChildren();
        updatePreviewProjection(false);
        emit adjustmentsDrawerSettled(adjustmentsDrawerTargetOpen());
    }
    if (reduce && m_cropContextAnimation->state() != QAbstractAnimation::Stopped)
    {
        m_cropContextAnimation->stop();
        m_cropContextProgress = cropContextStripTargetOpen() ? 0.0 : 1.0;
        layoutCropContextStrip();
        if (!cropContextStripTargetOpen() && m_cropContextStrip != nullptr)
        {
            m_cropContextStrip->hide();
        }
        updatePreviewProjection(false);
        emit cropContextStripSettled(cropContextStripTargetOpen());
    }
}

// 목적: 현재 motion/effect 감소 preference 조회
// 입력: 없음
// 출력: animation을 생략하면 true
bool EdgeDrawerWorkspace::reduceMotionAndEffects() const noexcept
{
    return m_reduceMotionAndEffects;
}

// 목적: 저장된 drawer presentation을 animation 없이 한 번에 복원
// 입력: state: Open/Closed, 좌우 너비와 마지막 active drawer
// 출력: 현재 layout geometry와 Preview projection이 terminal state에 맞게 갱신
void EdgeDrawerWorkspace::restoreDrawerState(const settings::DrawerWorkspaceState& state)
{
    m_catalogAnimation->stop();
    m_adjustmentsAnimation->stop();
    m_catalogDrawerOpen = state.catalogOpen;
    m_adjustmentsDrawerOpen = state.adjustmentsOpen;
    m_catalogDrawerProgress = catalogDrawerTargetOpen() ? 0.0 : 1.0;
    m_adjustmentsDrawerProgress = adjustmentsDrawerTargetOpen() ? 0.0 : 1.0;
    m_lastActiveDrawer = state.lastActive;
    m_dockedSizes = {
        state.catalogWidth, std::max(1, width() - state.catalogWidth - state.adjustmentsWidth), state.adjustmentsWidth};
    if (m_layoutMode == settings::WorkspaceLayoutMode::Docked)
    {
        m_dockedSplitter->setSizes(m_dockedSizes);
        return;
    }
    layoutEdgeDrawerChildren();
    updatePreviewProjection(false);
}

// 목적: persistence에 필요한 현재 drawer presentation 조회
// 입력: 없음
// 출력: Open/Closed, 좌우 너비와 마지막 active drawer snapshot
settings::DrawerWorkspaceState EdgeDrawerWorkspace::drawerState() const
{
    const QList<int> sizes =
        m_layoutMode == settings::WorkspaceLayoutMode::Docked && !m_distractionFree && m_dockedSplitter->count() == 3
            ? m_dockedSplitter->sizes()
            : m_dockedSizes;
    return {m_catalogDrawerOpen,
            m_adjustmentsDrawerOpen,
            sizes.size() > 0 ? sizes.at(0) : DefaultCatalogWidth,
            sizes.size() > 2 ? sizes.at(2) : DefaultAdjustmentsWidth,
            m_lastActiveDrawer};
}

// 목적: 기존 Crop control widget을 Preview 위 context strip consumer로 등록
// 입력: strip: MainWindow가 소유한 Crop Reset/Apply widget
// 출력: widget이 editor canvas 상단 overlay geometry로 관리됨
void EdgeDrawerWorkspace::setCropContextStrip(QWidget* strip)
{
    m_cropContextAnimation->stop();
    m_cropContextStrip = strip;
    if (m_cropContextStrip == nullptr)
    {
        updatePreviewProjection(false);
        return;
    }
    m_cropContextStrip->setParent(m_editorSurface);
    m_cropContextStrip->setAutoFillBackground(true);
    m_cropContextStrip->setVisible(cropContextStripTargetOpen());
    layoutCropContextStrip();
    updatePreviewProjection(false);
}

// 목적: Crop mode lifecycle에 맞춰 context strip을 위쪽으로 표시 또는 수납
// 입력: open: true이면 표시, false이면 위쪽으로 수납
// 출력: Preview projection과 strip terminal geometry가 함께 전환
void EdgeDrawerWorkspace::setCropContextStripOpen(bool open)
{
    const qreal targetProgress = open && !m_distractionFree ? 0.0 : 1.0;
    if (m_cropContextStripOpen == open && qFuzzyCompare(m_cropContextProgress + 1.0, targetProgress + 1.0) &&
        m_cropContextAnimation->state() == QAbstractAnimation::Stopped)
    {
        return;
    }
    m_cropContextStripOpen = open;
    animateCropContextStripToTarget();
}

// 목적: Crop context strip의 목표 terminal state 조회
// 입력: 없음
// 출력: Crop mode와 함께 표시되는 상태면 true
bool EdgeDrawerWorkspace::isCropContextStripOpen() const noexcept
{
    return cropContextStripTargetOpen();
}

// 목적: 좌우 panel과 context strip을 한 번에 숨기는 집중 workspace 전환
// 입력: enabled: true이면 distraction-free 표시, false이면 진입 전 상태 복원
// 출력: Application bar와 Product state는 유지한 채 workspace presentation만 갱신
void EdgeDrawerWorkspace::setDistractionFree(bool enabled)
{
    if (m_distractionFree == enabled)
    {
        return;
    }
    completeActiveTransitions();
    if (enabled && m_layoutMode == settings::WorkspaceLayoutMode::Docked && m_dockedSplitter->count() == 3)
    {
        m_dockedSizes = m_dockedSplitter->sizes();
    }
    m_distractionFree = enabled;
    if (m_layoutMode == settings::WorkspaceLayoutMode::EdgeDrawer)
    {
        m_catalogDrawerToggleButton->setVisible(!enabled);
        m_adjustmentsDrawerToggleButton->setVisible(!enabled);
        animateCatalogDrawerToTarget();
        animateAdjustmentsDrawerToTarget();
    }
    else
    {
        m_catalogSurface->setVisible(!enabled);
        m_adjustmentsSurface->setVisible(!enabled);
        if (!enabled)
        {
            m_dockedSplitter->setSizes(m_dockedSizes);
        }
        updatePreviewProjection(!m_reduceMotionAndEffects);
    }
    animateCropContextStripToTarget();
}

// 목적: 현재 distraction-free workspace 표시 여부 조회
// 입력: 없음
// 출력: 좌우 panel과 context strip을 일시적으로 숨기고 있으면 true
bool EdgeDrawerWorkspace::isDistractionFree() const noexcept
{
    return m_distractionFree;
}

// 목적: window resize 뒤 active workspace와 overlay geometry 재계산
// 입력: event: Qt resize event
// 출력: Docked 또는 Edge Drawer child geometry 갱신
void EdgeDrawerWorkspace::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
    if (m_catalogAnimation->state() != QAbstractAnimation::Stopped)
    {
        m_catalogAnimation->stop();
        m_catalogDrawerProgress = catalogDrawerTargetOpen() ? 0.0 : 1.0;
        if (m_previewWidget != nullptr)
        {
            m_previewWidget->completePresentationTransition();
        }
    }
    if (m_adjustmentsAnimation->state() != QAbstractAnimation::Stopped)
    {
        m_adjustmentsAnimation->stop();
        m_adjustmentsDrawerProgress = adjustmentsDrawerTargetOpen() ? 0.0 : 1.0;
        if (m_previewWidget != nullptr)
        {
            m_previewWidget->completePresentationTransition();
        }
    }
    if (m_cropContextAnimation->state() != QAbstractAnimation::Stopped)
    {
        m_cropContextAnimation->stop();
        m_cropContextProgress = cropContextStripTargetOpen() ? 0.0 : 1.0;
        if (m_previewWidget != nullptr)
        {
            m_previewWidget->completePresentationTransition();
        }
    }
    m_catalogDragActive = false;
    m_adjustmentsDragActive = false;
    m_catalogDrawerToggleButton->setDown(false);
    m_adjustmentsDrawerToggleButton->setDown(false);
    m_dockedSplitter->setGeometry(rect());
    m_edgeDrawerPage->setGeometry(rect());
    if (m_layoutMode == settings::WorkspaceLayoutMode::EdgeDrawer)
    {
        layoutEdgeDrawerChildren();
    }
    layoutCropContextStrip();
    updatePreviewProjection(false);
}

// 목적: Crop 우선순위를 보존하면서 Escape로 active drawer를 닫음
// 입력: event: keyboard 입력
// 출력: Crop cancel 또는 drawer close가 처리되면 event 소비
void EdgeDrawerWorkspace::keyPressEvent(QKeyEvent* event)
{
    if (event->key() != Qt::Key_Escape || m_layoutMode != settings::WorkspaceLayoutMode::EdgeDrawer ||
        m_distractionFree || QApplication::activePopupWidget() != nullptr)
    {
        QWidget::keyPressEvent(event);
        return;
    }
    if (m_previewWidget != nullptr && m_previewWidget->isCropEditing())
    {
        QKeyEvent cropEvent(
            event->type(), event->key(), event->modifiers(), event->text(), event->isAutoRepeat(), event->count());
        QApplication::sendEvent(m_previewWidget, &cropEvent);
        event->accept();
        return;
    }
    const settings::WorkspaceDrawer target = escapeTargetDrawer();
    if (target == settings::WorkspaceDrawer::Catalog && m_catalogDrawerOpen)
    {
        m_lastActiveDrawer = target;
        m_catalogDrawerToggleButton->setFocus();
        setCatalogDrawerOpen(false);
        event->accept();
        return;
    }
    if (target == settings::WorkspaceDrawer::Adjustments && m_adjustmentsDrawerOpen)
    {
        m_lastActiveDrawer = target;
        m_adjustmentsDrawerToggleButton->setFocus();
        setAdjustmentsDrawerOpen(false);
        event->accept();
        return;
    }
    QWidget::keyPressEvent(event);
}

// 목적: DPI 변경과 window 비활성화 때 partial transition을 terminal로 정리
// 입력: event: Qt widget lifecycle event
// 출력: base event 처리 결과와 일관된 drawer geometry
bool EdgeDrawerWorkspace::event(QEvent* event)
{
    const bool result = QWidget::event(event);
    if (event->type() == QEvent::WindowDeactivate || event->type() == QEvent::DevicePixelRatioChange)
    {
        completeActiveTransitions();
    }
    return result;
}

// 목적: Catalog와 Adjustments handle event를 각 방향 gesture로 분기
// 입력: watched/event: drawer handle과 pointer lifecycle event
// 출력: drag event를 소비했으면 true
bool EdgeDrawerWorkspace::eventFilter(QObject* watched, QEvent* event)
{
    if (m_layoutMode != settings::WorkspaceLayoutMode::EdgeDrawer)
    {
        return QWidget::eventFilter(watched, event);
    }
    if (watched == m_edgeDrawerPage)
    {
        return handlePullTabRevealZoneEvent(event);
    }
    if (watched == m_adjustmentsDrawerToggleButton)
    {
        return handleAdjustmentsDrawerEvent(event);
    }
    if (watched != m_catalogDrawerToggleButton)
    {
        return QWidget::eventFilter(watched, event);
    }
    auto* const mouseEvent = dynamic_cast<QMouseEvent*>(event);
    if (mouseEvent == nullptr || mouseEvent->button() == Qt::RightButton)
    {
        return QWidget::eventFilter(watched, event);
    }
    if (event->type() == QEvent::MouseButtonPress && mouseEvent->button() == Qt::LeftButton)
    {
        m_lastActiveDrawer = settings::WorkspaceDrawer::Catalog;
        if (m_catalogAnimation->state() != QAbstractAnimation::Stopped)
        {
            m_catalogAnimation->stop();
            if (m_previewWidget != nullptr)
            {
                m_previewWidget->completePresentationTransition();
            }
        }
        m_catalogDragActive = true;
        m_catalogDragMoved = false;
        m_catalogDragStartProgress = m_catalogDrawerProgress;
        m_catalogDragStartGlobalY = mouseEvent->globalPosition().y();
        return false;
    }
    if (event->type() == QEvent::MouseMove && m_catalogDragActive)
    {
        const qreal delta = mouseEvent->globalPosition().y() - m_catalogDragStartGlobalY;
        m_catalogDragMoved = m_catalogDragMoved || std::abs(delta) >= MinimumDragDistance;
        if (m_catalogDragMoved)
        {
            m_catalogDrawerProgress =
                std::clamp(m_catalogDragStartProgress - delta / std::max(1, m_edgeDrawerPage->height()), 0.0, 1.0);
            layoutEdgeDrawerChildren();
            mouseEvent->accept();
            return true;
        }
    }
    if (event->type() == QEvent::MouseButtonRelease && mouseEvent->button() == Qt::LeftButton && m_catalogDragActive)
    {
        m_catalogDragActive = false;
        if (!m_catalogDragMoved)
        {
            return false;
        }
        const int snapDistance = drawerSnapDistance(m_edgeDrawerPage->height());
        const qreal drawerTravel = std::max(1, m_edgeDrawerPage->height());
        const bool nearOpen = m_catalogDrawerProgress * drawerTravel <= snapDistance;
        const bool nearClosed = (1.0 - m_catalogDrawerProgress) * drawerTravel <= snapDistance;
        m_catalogDrawerToggleButton->setDown(false);
        if (nearOpen)
        {
            setCatalogDrawerOpen(true);
        }
        else if (nearClosed)
        {
            setCatalogDrawerOpen(false);
        }
        else
        {
            m_catalogDrawerOpen = true;
            layoutEdgeDrawerChildren();
            updatePreviewProjection(false);
            emit drawerStateChanged();
        }
        mouseEvent->accept();
        return true;
    }
    return QWidget::eventFilter(watched, event);
}

// 목적: 외접 reveal zone hover를 masked Pull Tab 표시 상태에 투영
// 입력: event: Edge Drawer page의 hover lifecycle event
// 출력: click을 차단하지 않고 각 tab의 reveal 상태만 갱신
bool EdgeDrawerWorkspace::handlePullTabRevealZoneEvent(QEvent* event)
{
    if (event->type() == QEvent::HoverLeave)
    {
        m_edgeDrawerPointerPositionKnown = false;
    }
    else if (event->type() == QEvent::HoverEnter || event->type() == QEvent::HoverMove)
    {
        const auto* const hoverEvent = static_cast<QHoverEvent*>(event);
        m_lastEdgeDrawerPointerPosition = hoverEvent->position().toPoint();
        m_edgeDrawerPointerPositionKnown = true;
    }
    syncPullTabRevealZones();
    return QWidget::eventFilter(m_edgeDrawerPage, event);
}

// 목적: 마지막 pointer 위치와 현재 drawer geometry로 Pull Tab 표시 상태 재평가
// 입력: 없음
// 출력: 이동 전 reveal zone의 stale 표시 상태 제거
void EdgeDrawerWorkspace::syncPullTabRevealZones()
{
    auto* const catalogPullTab = static_cast<DrawerPullTab*>(m_catalogDrawerToggleButton);
    auto* const adjustmentsPullTab = static_cast<DrawerPullTab*>(m_adjustmentsDrawerToggleButton);
    catalogPullTab->setRevealZoneNear(
        m_edgeDrawerPointerPositionKnown &&
        m_catalogDrawerToggleButton->geometry().contains(m_lastEdgeDrawerPointerPosition));
    adjustmentsPullTab->setRevealZoneNear(
        m_edgeDrawerPointerPositionKnown &&
        m_adjustmentsDrawerToggleButton->geometry().contains(m_lastEdgeDrawerPointerPosition));
}

// 목적: Adjustments handle의 click과 아래쪽 vertical drag를 충돌 없이 구분
// 입력: event: handle pointer lifecycle event
// 출력: drag event를 소비했으면 true
bool EdgeDrawerWorkspace::handleAdjustmentsDrawerEvent(QEvent* event)
{
    auto* const mouseEvent = dynamic_cast<QMouseEvent*>(event);
    if (mouseEvent == nullptr || mouseEvent->button() == Qt::RightButton)
    {
        return QWidget::eventFilter(m_adjustmentsDrawerToggleButton, event);
    }
    if (event->type() == QEvent::MouseButtonPress && mouseEvent->button() == Qt::LeftButton)
    {
        m_lastActiveDrawer = settings::WorkspaceDrawer::Adjustments;
        if (m_adjustmentsAnimation->state() != QAbstractAnimation::Stopped)
        {
            m_adjustmentsAnimation->stop();
            if (m_previewWidget != nullptr)
            {
                m_previewWidget->completePresentationTransition();
            }
        }
        m_adjustmentsDragActive = true;
        m_adjustmentsDragMoved = false;
        m_adjustmentsDragStartProgress = m_adjustmentsDrawerProgress;
        m_adjustmentsDragStartGlobalY = mouseEvent->globalPosition().y();
        return false;
    }
    if (event->type() == QEvent::MouseMove && m_adjustmentsDragActive)
    {
        const qreal delta = mouseEvent->globalPosition().y() - m_adjustmentsDragStartGlobalY;
        m_adjustmentsDragMoved = m_adjustmentsDragMoved || std::abs(delta) >= MinimumDragDistance;
        if (m_adjustmentsDragMoved)
        {
            m_adjustmentsDrawerProgress =
                std::clamp(m_adjustmentsDragStartProgress + delta / std::max(1, m_edgeDrawerPage->height()), 0.0, 1.0);
            layoutEdgeDrawerChildren();
            mouseEvent->accept();
            return true;
        }
    }
    if (event->type() == QEvent::MouseButtonRelease && mouseEvent->button() == Qt::LeftButton &&
        m_adjustmentsDragActive)
    {
        m_adjustmentsDragActive = false;
        if (!m_adjustmentsDragMoved)
        {
            return false;
        }
        const int snapDistance = drawerSnapDistance(m_edgeDrawerPage->height());
        const qreal drawerTravel = std::max(1, m_edgeDrawerPage->height());
        const bool nearOpen = m_adjustmentsDrawerProgress * drawerTravel <= snapDistance;
        const bool nearClosed = (1.0 - m_adjustmentsDrawerProgress) * drawerTravel <= snapDistance;
        m_adjustmentsDrawerToggleButton->setDown(false);
        if (nearOpen)
        {
            setAdjustmentsDrawerOpen(true);
        }
        else if (nearClosed)
        {
            setAdjustmentsDrawerOpen(false);
        }
        else
        {
            m_adjustmentsDrawerOpen = true;
            layoutEdgeDrawerChildren();
            updatePreviewProjection(false);
            emit drawerStateChanged();
        }
        mouseEvent->accept();
        return true;
    }
    return QWidget::eventFilter(m_adjustmentsDrawerToggleButton, event);
}

// 목적: 기존 세 panel을 QSplitter ownership과 geometry로 복원
// 입력: 없음
// 출력: Docked layout 표시와 마지막 splitter 크기 복원
void EdgeDrawerWorkspace::activateDockedLayout()
{
    m_catalogAnimation->stop();
    m_adjustmentsAnimation->stop();
    m_cropContextAnimation->stop();
    m_cropContextProgress = cropContextStripTargetOpen() ? 0.0 : 1.0;
    m_edgeDrawerPage->hide();
    m_catalogDrawerToggleButton->hide();
    m_adjustmentsDrawerToggleButton->hide();
    m_catalogSurface->clearMask();
    m_adjustmentsSurface->clearMask();
    applyDrawerScrollOcclusion(m_catalogSurface, 0, 0);
    applyDrawerScrollOcclusion(m_adjustmentsSurface, 0, 0);
    m_catalogSurface->setAutoFillBackground(m_catalogAutoFillBackground);
    m_adjustmentsSurface->setAutoFillBackground(m_adjustmentsAutoFillBackground);
    m_dockedSplitter->setGeometry(rect());
    m_dockedSplitter->addWidget(m_catalogSurface);
    m_dockedSplitter->addWidget(m_editorSurface);
    m_dockedSplitter->addWidget(m_adjustmentsSurface);
    m_dockedSplitter->setStretchFactor(0, 0);
    m_dockedSplitter->setStretchFactor(1, 1);
    m_dockedSplitter->setStretchFactor(2, 0);
    m_dockedSplitter->setSizes(m_dockedSizes);
    m_catalogSurface->setVisible(!m_distractionFree);
    m_editorSurface->show();
    m_adjustmentsSurface->setVisible(!m_distractionFree);
    m_dockedSplitter->show();
    layoutCropContextStrip();
    updatePreviewProjection(false);
}

// 목적: 세 panel을 full-bleed Preview 위 overlay ownership으로 전환
// 입력: 없음
// 출력: Edge Drawer page 표시와 current terminal geometry 적용
void EdgeDrawerWorkspace::activateEdgeDrawerLayout()
{
    if (m_dockedSplitter->count() == 3 && !m_distractionFree)
    {
        m_dockedSizes = m_dockedSplitter->sizes();
    }
    m_dockedSplitter->hide();
    m_catalogSurface->setParent(m_edgeDrawerPage);
    m_editorSurface->setParent(m_edgeDrawerPage);
    m_adjustmentsSurface->setParent(m_edgeDrawerPage);
    m_catalogSurface->setAutoFillBackground(true);
    m_adjustmentsSurface->setAutoFillBackground(true);
    m_catalogSurface->show();
    m_editorSurface->show();
    m_adjustmentsSurface->show();
    m_catalogDrawerToggleButton->setVisible(!m_distractionFree);
    m_adjustmentsDrawerToggleButton->setVisible(!m_distractionFree);
    m_edgeDrawerPage->setGeometry(rect());
    m_edgeDrawerPage->show();
    layoutEdgeDrawerChildren();
    layoutCropContextStrip();
    updatePreviewProjection(false);
}

// 목적: 현재 Edge Drawer terminal state를 child geometry에 투영
// 입력: 없음
// 출력: Preview full-bleed, Catalog left overlay, Adjustments right overlay 배치
void EdgeDrawerWorkspace::layoutEdgeDrawerChildren()
{
    const QRect canvas = m_edgeDrawerPage->rect();
    if (canvas.isEmpty())
    {
        return;
    }
    const int catalogWidth = catalogDrawerWidth();
    const int adjustmentsWidth = adjustmentsDrawerWidth();
    const int catalogVisibleHeight =
        std::clamp(canvas.height() - qRound(canvas.height() * m_catalogDrawerProgress), 0, canvas.height());
    const int adjustmentsHiddenHeight =
        std::clamp(qRound(canvas.height() * m_adjustmentsDrawerProgress), 0, canvas.height());
    const int adjustmentsVisibleHeight = canvas.height() - adjustmentsHiddenHeight;

    m_editorSurface->setGeometry(canvas);
    m_catalogSurface->setGeometry(0, 0, catalogWidth, canvas.height());
    m_adjustmentsSurface->setGeometry(canvas.width() - adjustmentsWidth, 0, adjustmentsWidth, canvas.height());
    m_catalogSurface->setMask(QRegion(0, 0, catalogWidth, catalogVisibleHeight));
    m_adjustmentsSurface->setMask(QRegion(0, adjustmentsHiddenHeight, adjustmentsWidth, adjustmentsVisibleHeight));
    m_catalogSurface->setVisible(catalogVisibleHeight > 0 && !m_distractionFree);
    m_adjustmentsSurface->setVisible(adjustmentsVisibleHeight > 0 && !m_distractionFree);
    applyDrawerScrollOcclusion(m_catalogSurface, 0, canvas.height() - catalogVisibleHeight);
    applyDrawerScrollOcclusion(m_adjustmentsSurface, adjustmentsHiddenHeight, 0);
    m_editorSurface->lower();
    m_catalogSurface->raise();
    m_adjustmentsSurface->raise();
    updateCatalogDrawerHandle();
    updateAdjustmentsDrawerHandle();
    syncPullTabRevealZones();
    m_catalogDrawerToggleButton->raise();
    m_adjustmentsDrawerToggleButton->raise();
}

// 목적: Catalog terminal state에 맞춰 handle 위치와 접근성 text 갱신
// 입력: 없음
// 출력: Catalog leading edge를 따르는 handle과 Open/Closed action text 갱신
void EdgeDrawerWorkspace::updateCatalogDrawerHandle()
{
    m_catalogDrawerToggleButton->setText({});
    m_catalogDrawerToggleButton->setAccessibleName(catalogDrawerTargetOpen() ? tr("Close Catalog drawer")
                                                                             : tr("Open Catalog drawer"));
    m_catalogDrawerToggleButton->setToolTip(catalogDrawerTargetOpen() ? tr("Move Catalog drawer up")
                                                                      : tr("Open Catalog drawer"));
    auto* const pullTab = static_cast<DrawerPullTab*>(m_catalogDrawerToggleButton);
    pullTab->setArrowDirection(catalogDrawerTargetOpen() ? Qt::UpArrow : Qt::DownArrow);
    pullTab->setForcedVisible(m_catalogDragActive || m_catalogAnimation->state() != QAbstractAnimation::Stopped);
    const int x =
        std::clamp((catalogDrawerWidth() - PullTabWidth) / 2, 0, std::max(0, m_edgeDrawerPage->width() - PullTabWidth));
    const int leadingEdge =
        std::clamp(m_edgeDrawerPage->height() - qRound(m_edgeDrawerPage->height() * m_catalogDrawerProgress),
                   0,
                   m_edgeDrawerPage->height());
    const int y =
        std::clamp(leadingEdge - PullTabBoundaryLineOffset, 0, std::max(0, m_edgeDrawerPage->height() - PullTabHeight));
    pullTab->move(x, y);
}

// 목적: Adjustments terminal state에 맞춰 handle 위치와 접근성 text 갱신
// 입력: 없음
// 출력: Adjustments leading edge를 따르는 handle과 Open/Closed action text 갱신
void EdgeDrawerWorkspace::updateAdjustmentsDrawerHandle()
{
    m_adjustmentsDrawerToggleButton->setText({});
    m_adjustmentsDrawerToggleButton->setAccessibleName(adjustmentsDrawerTargetOpen() ? tr("Close Adjustments drawer")
                                                                                     : tr("Open Adjustments drawer"));
    m_adjustmentsDrawerToggleButton->setToolTip(adjustmentsDrawerTargetOpen() ? tr("Move Adjustments drawer down")
                                                                              : tr("Open Adjustments drawer"));
    auto* const pullTab = static_cast<DrawerPullTab*>(m_adjustmentsDrawerToggleButton);
    pullTab->setArrowDirection(adjustmentsDrawerTargetOpen() ? Qt::DownArrow : Qt::UpArrow);
    pullTab->setForcedVisible(m_adjustmentsDragActive ||
                              m_adjustmentsAnimation->state() != QAbstractAnimation::Stopped);
    const int drawerLeft = m_edgeDrawerPage->width() - adjustmentsDrawerWidth();
    const int x = std::clamp(drawerLeft + (adjustmentsDrawerWidth() - PullTabWidth) / 2,
                             0,
                             std::max(0, m_edgeDrawerPage->width() - PullTabWidth));
    const int leadingEdge =
        std::clamp(qRound(m_edgeDrawerPage->height() * m_adjustmentsDrawerProgress), 0, m_edgeDrawerPage->height());
    const int y = std::clamp(leadingEdge - PullTabHeight + PullTabBoundaryLineOffset,
                             0,
                             std::max(0, m_edgeDrawerPage->height() - PullTabHeight));
    pullTab->move(x, y);
}

// 목적: 현재 terminal target까지 drawer와 Preview projection transition 시작
// 입력: 없음
// 출력: reduced path는 즉시, 기본 path는 OutCubic animation 수행
void EdgeDrawerWorkspace::animateCatalogDrawerToTarget()
{
    m_catalogAnimation->stop();
    const bool targetOpen = catalogDrawerTargetOpen();
    const qreal targetProgress = targetOpen ? 0.0 : 1.0;
    updatePreviewProjection(!m_reduceMotionAndEffects);
    if (m_reduceMotionAndEffects || qFuzzyCompare(m_catalogDrawerProgress + 1.0, targetProgress + 1.0))
    {
        m_catalogDrawerProgress = targetProgress;
        layoutEdgeDrawerChildren();
        emit catalogDrawerSettled(targetOpen);
        emit drawerStateChanged();
        return;
    }
    const qreal startProgress = m_catalogDrawerProgress;
    const int duration = std::max(1, qRound(DrawerAnimationDurationMs * std::abs(targetProgress - startProgress)));
    m_catalogAnimation->setStartValue(startProgress);
    m_catalogAnimation->setEndValue(targetProgress);
    m_catalogAnimation->setDuration(duration);
    m_catalogAnimation->start();
}

// 목적: 현재 terminal target까지 Adjustments drawer와 Preview projection transition 시작
// 입력: 없음
// 출력: reduced path는 즉시, 기본 path는 OutCubic animation 수행
void EdgeDrawerWorkspace::animateAdjustmentsDrawerToTarget()
{
    m_adjustmentsAnimation->stop();
    const bool targetOpen = adjustmentsDrawerTargetOpen();
    const qreal targetProgress = targetOpen ? 0.0 : 1.0;
    updatePreviewProjection(!m_reduceMotionAndEffects);
    if (m_reduceMotionAndEffects || qFuzzyCompare(m_adjustmentsDrawerProgress + 1.0, targetProgress + 1.0))
    {
        m_adjustmentsDrawerProgress = targetProgress;
        layoutEdgeDrawerChildren();
        emit adjustmentsDrawerSettled(targetOpen);
        emit drawerStateChanged();
        return;
    }
    const qreal startProgress = m_adjustmentsDrawerProgress;
    const int duration = std::max(1, qRound(DrawerAnimationDurationMs * std::abs(targetProgress - startProgress)));
    m_adjustmentsAnimation->setStartValue(startProgress);
    m_adjustmentsAnimation->setEndValue(targetProgress);
    m_adjustmentsAnimation->setDuration(duration);
    m_adjustmentsAnimation->start();
}

// 목적: 현재 canvas에서 Catalog overlay 너비 계산
// 입력: 없음
// 출력: splitter 선호값과 canvas bounds로 제한된 너비
int EdgeDrawerWorkspace::catalogDrawerWidth() const
{
    const int preferred = m_dockedSizes.size() > 0 ? m_dockedSizes.at(0) : DefaultCatalogWidth;
    return constrainedOverlayWidth(preferred, MinimumOverlayWidth, MaximumCatalogWidth, m_edgeDrawerPage->width());
}

// 목적: 현재 canvas에서 Adjustments overlay 너비 계산
// 입력: 없음
// 출력: splitter 선호값과 canvas bounds로 제한된 너비
int EdgeDrawerWorkspace::adjustmentsDrawerWidth() const
{
    const int preferred = m_dockedSizes.size() > 2 ? m_dockedSizes.at(2) : DefaultAdjustmentsWidth;
    return constrainedOverlayWidth(preferred, MinimumOverlayWidth, MaximumAdjustmentsWidth, m_edgeDrawerPage->width());
}

// 목적: Catalog와 Adjustments target state의 occlusion을 제외한 Preview 영역 계산
// 입력: 없음
// 출력: PreviewWidget 좌표의 유효 visible rectangle
QRectF EdgeDrawerWorkspace::targetPreviewViewport() const
{
    if (m_previewWidget == nullptr || m_previewWidget->rect().isEmpty())
    {
        return {};
    }
    const int previewWidth = m_previewWidget->width();
    const int previewHeight = m_previewWidget->height();
    const bool edgeDrawer = m_layoutMode == settings::WorkspaceLayoutMode::EdgeDrawer;
    const int rightInset = edgeDrawer && adjustmentsDrawerTargetOpen()
                               ? std::min(adjustmentsDrawerWidth(), std::max(0, previewWidth - 1))
                               : 0;
    const int leftInset = edgeDrawer && catalogDrawerTargetOpen()
                              ? std::min(catalogDrawerWidth(), std::max(0, previewWidth - rightInset - 1))
                              : 0;
    const int topInset =
        cropContextStripTargetOpen() ? std::min(cropContextStripHeight(), std::max(0, previewHeight - 1)) : 0;
    return {qreal(leftInset),
            qreal(topInset),
            qreal(std::max(1, previewWidth - leftInset - rightInset)),
            qreal(std::max(1, previewHeight - topInset))};
}

// 목적: terminal visible region을 Preview camera에 한 번 전달
// 입력: animate: true이면 drawer보다 조금 긴 camera transition 사용
// 출력: Fit은 scale/center 전환, manual/100%는 scale 보존
void EdgeDrawerWorkspace::updatePreviewProjection(bool animate)
{
    if (m_previewWidget == nullptr)
    {
        return;
    }
    const QRectF viewport = targetPreviewViewport();
    if (!viewport.isEmpty())
    {
        m_previewWidget->setPresentationViewport(viewport,
                                                 animate ? DrawerAnimationDurationMs + ProjectionAnimationLagMs : 0);
    }
}

// 목적: Crop context strip을 Preview 상단의 현재 transition 위치에 배치
// 입력: 없음
// 출력: Preview 크기는 유지하고 strip만 overlay geometry로 갱신
void EdgeDrawerWorkspace::layoutCropContextStrip()
{
    if (m_cropContextStrip == nullptr || m_previewWidget == nullptr)
    {
        return;
    }
    const QRect previewGeometry = m_previewWidget->geometry();
    const int height = cropContextStripHeight();
    const int y = previewGeometry.top() - qRound(height * m_cropContextProgress);
    m_cropContextStrip->setGeometry(previewGeometry.left(), y, previewGeometry.width(), height);
    m_cropContextStrip->raise();
}

// 목적: Crop context strip을 목표 terminal까지 전환
// 입력: 없음
// 출력: reduced path는 즉시, 기본 path는 위쪽 OutCubic animation 수행
void EdgeDrawerWorkspace::animateCropContextStripToTarget()
{
    m_cropContextAnimation->stop();
    const bool targetOpen = cropContextStripTargetOpen();
    const qreal targetProgress = targetOpen ? 0.0 : 1.0;
    if (m_cropContextStrip != nullptr)
    {
        m_cropContextStrip->show();
        m_cropContextStrip->raise();
    }
    updatePreviewProjection(!m_reduceMotionAndEffects);
    if (m_reduceMotionAndEffects || qFuzzyCompare(m_cropContextProgress + 1.0, targetProgress + 1.0))
    {
        m_cropContextProgress = targetProgress;
        layoutCropContextStrip();
        if (!targetOpen && m_cropContextStrip != nullptr)
        {
            m_cropContextStrip->hide();
        }
        emit cropContextStripSettled(targetOpen);
        return;
    }
    const qreal startProgress = m_cropContextProgress;
    const int duration = std::max(1, qRound(DrawerAnimationDurationMs * std::abs(targetProgress - startProgress)));
    m_cropContextAnimation->setStartValue(startProgress);
    m_cropContextAnimation->setEndValue(targetProgress);
    m_cropContextAnimation->setDuration(duration);
    m_cropContextAnimation->start();
}

// 목적: Crop context strip의 현재 고정 높이 계산
// 입력: 없음
// 출력: size hint 기준 최소 1 px 높이
int EdgeDrawerWorkspace::cropContextStripHeight() const
{
    return m_cropContextStrip != nullptr ? std::max(1, m_cropContextStrip->sizeHint().height()) : 0;
}

// 목적: distraction-free 상태를 반영한 Catalog drawer 목표 상태 계산
// 입력: 없음
// 출력: 현재 presentation에서 Catalog가 보여야 하면 true
bool EdgeDrawerWorkspace::catalogDrawerTargetOpen() const noexcept
{
    return m_catalogDrawerOpen && !m_distractionFree;
}

// 목적: distraction-free 상태를 반영한 Adjustments drawer 목표 상태 계산
// 입력: 없음
// 출력: 현재 presentation에서 Adjustments가 보여야 하면 true
bool EdgeDrawerWorkspace::adjustmentsDrawerTargetOpen() const noexcept
{
    return m_adjustmentsDrawerOpen && !m_distractionFree;
}

// 목적: distraction-free 상태를 반영한 Crop context strip 목표 상태 계산
// 입력: 없음
// 출력: 현재 presentation에서 context strip이 보여야 하면 true
bool EdgeDrawerWorkspace::cropContextStripTargetOpen() const noexcept
{
    return m_cropContextStripOpen && !m_distractionFree;
}

// 목적: 진행 중 animation과 drag를 현재 target terminal로 완료
// 입력: 없음
// 출력: drawer geometry, handle과 Preview projection 일치
void EdgeDrawerWorkspace::completeActiveTransitions()
{
    const bool catalogActive = m_catalogAnimation->state() != QAbstractAnimation::Stopped || m_catalogDragActive;
    const bool adjustmentsActive =
        m_adjustmentsAnimation->state() != QAbstractAnimation::Stopped || m_adjustmentsDragActive;
    const bool cropContextActive = m_cropContextAnimation->state() != QAbstractAnimation::Stopped;
    m_catalogAnimation->stop();
    m_adjustmentsAnimation->stop();
    m_cropContextAnimation->stop();
    m_catalogDrawerProgress = catalogDrawerTargetOpen() ? 0.0 : 1.0;
    m_adjustmentsDrawerProgress = adjustmentsDrawerTargetOpen() ? 0.0 : 1.0;
    m_cropContextProgress = cropContextStripTargetOpen() ? 0.0 : 1.0;
    m_catalogDragActive = false;
    m_adjustmentsDragActive = false;
    m_catalogDrawerToggleButton->setDown(false);
    m_adjustmentsDrawerToggleButton->setDown(false);
    if (m_previewWidget != nullptr)
    {
        m_previewWidget->completePresentationTransition();
    }
    if (m_layoutMode == settings::WorkspaceLayoutMode::EdgeDrawer)
    {
        layoutEdgeDrawerChildren();
    }
    layoutCropContextStrip();
    if (!cropContextStripTargetOpen() && m_cropContextStrip != nullptr)
    {
        m_cropContextStrip->hide();
    }
    updatePreviewProjection(false);
    if (catalogActive)
    {
        emit catalogDrawerSettled(catalogDrawerTargetOpen());
    }
    if (adjustmentsActive)
    {
        emit adjustmentsDrawerSettled(adjustmentsDrawerTargetOpen());
    }
    if (cropContextActive)
    {
        emit cropContextStripSettled(cropContextStripTargetOpen());
    }
    if (catalogActive || adjustmentsActive)
    {
        emit drawerStateChanged();
    }
}

// 목적: focus와 마지막 interaction 기준으로 Escape 대상 drawer 선택
// 입력: 없음
// 출력: 먼저 닫을 drawer
settings::WorkspaceDrawer EdgeDrawerWorkspace::escapeTargetDrawer() const
{
    QWidget* const focused = QApplication::focusWidget();
    if (focused != nullptr && (focused == m_catalogSurface || m_catalogSurface->isAncestorOf(focused)))
    {
        return settings::WorkspaceDrawer::Catalog;
    }
    if (focused != nullptr && (focused == m_adjustmentsSurface || m_adjustmentsSurface->isAncestorOf(focused)))
    {
        return settings::WorkspaceDrawer::Adjustments;
    }
    if (m_lastActiveDrawer == settings::WorkspaceDrawer::Catalog && !m_catalogDrawerOpen && m_adjustmentsDrawerOpen)
    {
        return settings::WorkspaceDrawer::Adjustments;
    }
    if (m_lastActiveDrawer == settings::WorkspaceDrawer::Adjustments && !m_adjustmentsDrawerOpen && m_catalogDrawerOpen)
    {
        return settings::WorkspaceDrawer::Catalog;
    }
    return m_lastActiveDrawer;
}

}  // namespace flexraw::ui::mainwindow
