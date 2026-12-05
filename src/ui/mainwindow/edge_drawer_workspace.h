#pragma once

#include <QList>
#include <QPoint>
#include <QWidget>

#include "editor_settings.h"

class QEvent;
class QKeyEvent;
class QResizeEvent;
class QSplitter;
class QToolButton;
class QVariantAnimation;

namespace flexraw::ui::editor
{
class PreviewWidget;
}

namespace flexraw::ui::mainwindow
{

class EdgeDrawerWorkspace final : public QWidget
{
    Q_OBJECT

public:
    // 목적: 기존 Docked layout과 opt-in Edge Drawer presentation을 같은 Qt workspace에 구성
    // 입력: panel/mode: 초기 구성, previewWidget: camera 대상, reduceMotionAndEffects: animation 감소
    // 출력: Docked splitter 또는 full-bleed Preview overlay가 활성화된 workspace
    EdgeDrawerWorkspace(QWidget* catalogSurface,
                        QWidget* editorSurface,
                        QWidget* adjustmentsSurface,
                        settings::WorkspaceLayoutMode mode,
                        editor::PreviewWidget* previewWidget = nullptr,
                        bool reduceMotionAndEffects = false,
                        QWidget* parent = nullptr);

    // 목적: 기존 widget state를 보존하며 Docked와 Edge Drawer presentation 전환
    // 입력: mode: 적용할 workspace layout
    // 출력: child ownership과 geometry가 선택한 mode로 갱신
    void setLayoutMode(settings::WorkspaceLayoutMode mode);

    // 목적: 현재 workspace presentation mode 조회
    // 입력: 없음
    // 출력: Docked 또는 EdgeDrawer
    [[nodiscard]] settings::WorkspaceLayoutMode layoutMode() const noexcept;

    // 목적: Edge Drawer mode의 Catalog terminal state 전환
    // 입력: open: true이면 좌측 overlay 표시, false이면 아래쪽으로 수납
    // 출력: Product state 변경 없이 Catalog geometry와 손잡이 갱신
    void setCatalogDrawerOpen(bool open);

    // 목적: 현재 Catalog drawer terminal state 조회
    // 입력: 없음
    // 출력: Catalog overlay가 열린 상태면 true
    [[nodiscard]] bool isCatalogDrawerOpen() const noexcept;

    // 목적: Edge Drawer mode의 Adjustments terminal state 전환
    // 입력: open: true이면 우측 overlay 표시, false이면 위쪽으로 수납
    // 출력: Product state 변경 없이 Adjustments geometry와 손잡이 갱신
    void setAdjustmentsDrawerOpen(bool open);

    // 목적: 현재 Adjustments drawer terminal state 조회
    // 입력: 없음
    // 출력: Adjustments overlay가 열린 상태면 true
    [[nodiscard]] bool isAdjustmentsDrawerOpen() const noexcept;

    // 목적: drawer와 camera transition의 animation 사용 여부 전환
    // 입력: reduce: true이면 진행 중 animation을 terminal로 즉시 완료
    // 출력: 이후 snap과 projection에 즉시 또는 animated path 적용
    void setReduceMotionAndEffects(bool reduce);

    // 목적: 현재 motion/effect 감소 preference 조회
    // 입력: 없음
    // 출력: animation을 생략하면 true
    [[nodiscard]] bool reduceMotionAndEffects() const noexcept;

    // 목적: 저장된 drawer presentation을 animation 없이 한 번에 복원
    // 입력: state: Open/Closed, 좌우 너비와 마지막 active drawer
    // 출력: 현재 layout geometry와 Preview projection이 terminal state에 맞게 갱신
    void restoreDrawerState(const settings::DrawerWorkspaceState& state);

    // 목적: persistence에 필요한 현재 drawer presentation 조회
    // 입력: 없음
    // 출력: Open/Closed, 좌우 너비와 마지막 active drawer snapshot
    [[nodiscard]] settings::DrawerWorkspaceState drawerState() const;

    // 목적: 기존 Crop control widget을 Preview 위 context strip consumer로 등록
    // 입력: strip: MainWindow가 소유한 Crop Reset/Apply widget
    // 출력: widget이 editor canvas 상단 overlay geometry로 관리됨
    void setCropContextStrip(QWidget* strip);

    // 목적: Crop mode lifecycle에 맞춰 context strip을 위쪽으로 표시 또는 수납
    // 입력: open: true이면 표시, false이면 위쪽으로 수납
    // 출력: Preview projection과 strip terminal geometry가 함께 전환
    void setCropContextStripOpen(bool open);

    // 목적: Crop context strip의 목표 terminal state 조회
    // 입력: 없음
    // 출력: Crop mode와 함께 표시되는 상태면 true
    [[nodiscard]] bool isCropContextStripOpen() const noexcept;

    // 목적: 좌우 panel과 context strip을 한 번에 숨기는 집중 workspace 전환
    // 입력: enabled: true이면 distraction-free 표시, false이면 진입 전 상태 복원
    // 출력: Application bar와 Product state는 유지한 채 workspace presentation만 갱신
    void setDistractionFree(bool enabled);

    // 목적: 현재 distraction-free workspace 표시 여부 조회
    // 입력: 없음
    // 출력: 좌우 panel과 context strip을 일시적으로 숨기고 있으면 true
    [[nodiscard]] bool isDistractionFree() const noexcept;

signals:
    // 목적: Catalog drawer가 Open 또는 Closed terminal에 도달했음을 알림
    // 입력: open: 도달한 terminal state
    // 출력: benchmark와 UI observer가 terminal 완료를 관찰
    void catalogDrawerSettled(bool open);

    // 목적: Adjustments drawer가 Open 또는 Closed terminal에 도달했음을 알림
    // 입력: open: 도달한 terminal state
    // 출력: benchmark와 UI observer가 terminal 완료를 관찰
    void adjustmentsDrawerSettled(bool open);

    // 목적: persistence 대상 drawer state가 terminal에서 변경됐음을 알림
    // 입력: 없음
    // 출력: consumer가 현재 drawerState를 저장할 수 있음
    void drawerStateChanged();

    // 목적: Crop context strip이 Open 또는 Closed terminal에 도달했음을 알림
    // 입력: open: 도달한 terminal state
    // 출력: UI test와 observer가 animation 완료를 관찰
    void cropContextStripSettled(bool open);

protected:
    // 목적: window resize 뒤 active workspace와 overlay geometry 재계산
    // 입력: event: Qt resize event
    // 출력: Docked 또는 Edge Drawer child geometry 갱신
    void resizeEvent(QResizeEvent* event) override;

    // 목적: Crop 우선순위를 보존하면서 Escape로 active drawer를 닫음
    // 입력: event: keyboard 입력
    // 출력: Crop cancel 또는 drawer close가 처리되면 event 소비
    void keyPressEvent(QKeyEvent* event) override;

    // 목적: DPI 변경과 window 비활성화 때 partial transition을 terminal로 정리
    // 입력: event: Qt widget lifecycle event
    // 출력: base event 처리 결과와 일관된 drawer geometry
    bool event(QEvent* event) override;

    // 목적: Catalog와 Adjustments handle event를 각 방향 gesture로 분기
    // 입력: watched/event: drawer handle과 pointer lifecycle event
    // 출력: drag event를 소비했으면 true
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    // 목적: 외접 reveal zone hover를 masked Pull Tab 표시 상태에 투영
    // 입력: event: Edge Drawer page의 hover lifecycle event
    // 출력: click을 차단하지 않고 각 tab의 reveal 상태만 갱신
    bool handlePullTabRevealZoneEvent(QEvent* event);

    // 목적: 마지막 pointer 위치와 현재 drawer geometry로 Pull Tab 표시 상태 재평가
    // 입력: 없음
    // 출력: 이동 전 reveal zone의 stale 표시 상태 제거
    void syncPullTabRevealZones();

    // 목적: 기존 세 panel을 QSplitter ownership과 geometry로 복원
    // 입력: 없음
    // 출력: Docked layout 표시와 마지막 splitter 크기 복원
    void activateDockedLayout();

    // 목적: 세 panel을 full-bleed Preview 위 overlay ownership으로 전환
    // 입력: 없음
    // 출력: Edge Drawer page 표시와 current terminal geometry 적용
    void activateEdgeDrawerLayout();

    // 목적: 현재 Edge Drawer terminal state를 child geometry에 투영
    // 입력: 없음
    // 출력: Preview full-bleed, Catalog left overlay, Adjustments right overlay 배치
    void layoutEdgeDrawerChildren();

    // 목적: Catalog terminal state에 맞춰 handle 위치와 접근성 text 갱신
    // 입력: 없음
    // 출력: 좌측 하단의 이동 방향 handle과 Open/Closed action text 갱신
    void updateCatalogDrawerHandle();

    // 목적: Adjustments terminal state에 맞춰 handle 위치와 접근성 text 갱신
    // 입력: 없음
    // 출력: 우측 상단의 이동 방향 handle과 Open/Closed action text 갱신
    void updateAdjustmentsDrawerHandle();

    // 목적: 현재 terminal target까지 drawer와 Preview projection transition 시작
    // 입력: 없음
    // 출력: reduced path는 즉시, 기본 path는 OutCubic animation 수행
    void animateCatalogDrawerToTarget();

    // 목적: 현재 terminal target까지 Adjustments drawer와 Preview projection transition 시작
    // 입력: 없음
    // 출력: reduced path는 즉시, 기본 path는 OutCubic animation 수행
    void animateAdjustmentsDrawerToTarget();

    // 목적: Adjustments handle의 click과 위쪽 vertical drag를 충돌 없이 구분
    // 입력: event: handle pointer lifecycle event
    // 출력: drag event를 소비했으면 true
    bool handleAdjustmentsDrawerEvent(QEvent* event);

    // 목적: 현재 canvas에서 Catalog overlay 너비 계산
    // 입력: 없음
    // 출력: splitter 선호값과 canvas bounds로 제한된 너비
    [[nodiscard]] int catalogDrawerWidth() const;

    // 목적: 현재 canvas에서 Adjustments overlay 너비 계산
    // 입력: 없음
    // 출력: splitter 선호값과 canvas bounds로 제한된 너비
    [[nodiscard]] int adjustmentsDrawerWidth() const;

    // 목적: Catalog target state와 고정 Adjustments occlusion을 제외한 Preview 영역 계산
    // 입력: 없음
    // 출력: PreviewWidget 좌표의 유효 visible rectangle
    [[nodiscard]] QRectF targetPreviewViewport() const;

    // 목적: terminal visible region을 Preview camera에 한 번 전달
    // 입력: animate: true이면 drawer보다 조금 긴 camera transition 사용
    // 출력: Fit은 scale/center 전환, manual/100%는 scale 보존
    void updatePreviewProjection(bool animate);

    // 목적: Crop context strip을 Preview 상단의 현재 transition 위치에 배치
    // 입력: 없음
    // 출력: Preview 크기는 유지하고 strip만 overlay geometry로 갱신
    void layoutCropContextStrip();

    // 목적: Crop context strip을 목표 terminal까지 전환
    // 입력: 없음
    // 출력: reduced path는 즉시, 기본 path는 위쪽 OutCubic animation 수행
    void animateCropContextStripToTarget();

    // 목적: Crop context strip의 현재 고정 높이 계산
    // 입력: 없음
    // 출력: size hint 기준 최소 1 px 높이
    [[nodiscard]] int cropContextStripHeight() const;

    // 목적: distraction-free 상태를 반영한 Catalog drawer 목표 상태 계산
    // 입력: 없음
    // 출력: 현재 presentation에서 Catalog가 보여야 하면 true
    [[nodiscard]] bool catalogDrawerTargetOpen() const noexcept;

    // 목적: distraction-free 상태를 반영한 Adjustments drawer 목표 상태 계산
    // 입력: 없음
    // 출력: 현재 presentation에서 Adjustments가 보여야 하면 true
    [[nodiscard]] bool adjustmentsDrawerTargetOpen() const noexcept;

    // 목적: distraction-free 상태를 반영한 Crop context strip 목표 상태 계산
    // 입력: 없음
    // 출력: 현재 presentation에서 context strip이 보여야 하면 true
    [[nodiscard]] bool cropContextStripTargetOpen() const noexcept;

    // 목적: 진행 중 animation과 drag를 현재 target terminal로 완료
    // 입력: 없음
    // 출력: drawer geometry, handle과 Preview projection 일치
    void completeActiveTransitions();

    // 목적: focus와 마지막 interaction 기준으로 Escape 대상 drawer 선택
    // 입력: 없음
    // 출력: 먼저 닫을 drawer
    [[nodiscard]] settings::WorkspaceDrawer escapeTargetDrawer() const;

    QWidget* m_catalogSurface{nullptr};
    QWidget* m_editorSurface{nullptr};
    QWidget* m_adjustmentsSurface{nullptr};
    QWidget* m_cropContextStrip{nullptr};
    editor::PreviewWidget* m_previewWidget{nullptr};
    QSplitter* m_dockedSplitter{nullptr};
    QWidget* m_edgeDrawerPage{nullptr};
    QToolButton* m_catalogDrawerToggleButton{nullptr};
    QToolButton* m_adjustmentsDrawerToggleButton{nullptr};
    QVariantAnimation* m_catalogAnimation{nullptr};
    QVariantAnimation* m_adjustmentsAnimation{nullptr};
    QVariantAnimation* m_cropContextAnimation{nullptr};
    QPoint m_lastEdgeDrawerPointerPosition;
    QList<int> m_dockedSizes{280, 920, 280};
    qreal m_catalogDrawerProgress{0.0};
    qreal m_catalogDragStartProgress{0.0};
    qreal m_catalogDragStartGlobalY{0.0};
    qreal m_adjustmentsDrawerProgress{0.0};
    qreal m_adjustmentsDragStartProgress{0.0};
    qreal m_adjustmentsDragStartGlobalY{0.0};
    qreal m_cropContextProgress{1.0};
    settings::WorkspaceLayoutMode m_layoutMode{settings::WorkspaceLayoutMode::Docked};
    settings::WorkspaceDrawer m_lastActiveDrawer{settings::WorkspaceDrawer::Catalog};
    bool m_catalogDrawerOpen{true};
    bool m_adjustmentsDrawerOpen{true};
    bool m_edgeDrawerPointerPositionKnown{false};
    bool m_cropContextStripOpen{false};
    bool m_distractionFree{false};
    bool m_reduceMotionAndEffects{false};
    bool m_catalogDragActive{false};
    bool m_catalogDragMoved{false};
    bool m_adjustmentsDragActive{false};
    bool m_adjustmentsDragMoved{false};
    bool m_catalogAutoFillBackground{false};
    bool m_adjustmentsAutoFillBackground{false};
};

}  // namespace flexraw::ui::mainwindow
