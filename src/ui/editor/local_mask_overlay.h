#pragma once

#include <optional>

#include <QPointF>
#include <QWidget>

#include "local_mask.h"
#include "preview_frame_context.h"

class QKeyEvent;
class QMouseEvent;
class QPaintEvent;

namespace flexraw::ui::editor
{

class PreviewWidget;

class LocalMaskOverlay final : public QWidget
{
    Q_OBJECT

public:
    // 목적: 기존 Preview camera 위에 독립 handle overlay 생성
    // 입력: preview: overlay보다 오래 사는 Qt parent/camera
    // 출력: image/processing state를 소유하지 않는 overlay
    explicit LocalMaskOverlay(PreviewWidget& preview);

    // 목적: 받은 canonical geometry를 표시하고 same-session pointer 보존
    // 입력: projection, mask: 받은 canonical 값, editable: 자신의 유효 draft 여부
    // 출력: handle paint/hit-test 갱신
    void present(std::optional<core::client::PreviewFrameProjection> projection,
                 std::optional<core::types::LocalExposureMask> mask,
                 bool editable);

signals:
    // 목적: handle drag의 canonical geometry 전달
    // 입력: geometry: 기존 parameter를 보존한 값
    // 출력: feature-scoped draft patch 요청
    void geometryRequested(core::types::LocalMaskGeometry geometry);
    // 목적: Enter에 의한 draft 확정 요청
    // 입력: 없음
    // 출력: commit command 요청
    void applyRequested();
    // 목적: Esc에 의한 draft 취소 요청
    // 입력: 없음
    // 출력: cancel command 요청
    void cancelRequested();

protected:
    // 목적: camera resize 뒤 overlay extent를 동기화
    // 입력: watched/event: parent event
    // 출력: 기본 event 전파 유지
    bool eventFilter(QObject* watched, QEvent* event) override;
    // 목적: canonical handle만 표시
    // 입력: event: Qt paint event
    // 출력: 기존 image를 가리지 않는 outline
    void paintEvent(QPaintEvent* event) override;
    // 목적: handle에서만 pointer 소유권 획득
    // 입력: event: widget pointer
    // 출력: hit이면 drag 시작, 아니면 기존 Preview로 전파
    void mousePressEvent(QMouseEvent* event) override;
    // 목적: 현재 camera로 pointer를 canonical geometry로 변환
    // 입력: event: widget pointer
    // 출력: feature-scoped geometry patch signal
    void mouseMoveEvent(QMouseEvent* event) override;
    // 목적: pointer 소유권만 해제하고 draft는 유지
    // 입력: event: pointer release
    // 출력: 자동 commit 없음
    void mouseReleaseEvent(QMouseEvent* event) override;
    // 목적: 명시적 Apply/Esc를 전달
    // 입력: event: Qt key
    // 출력: commit/cancel 요청 또는 기본 전파
    void keyPressEvent(QKeyEvent* event) override;

private:
    enum class Handle
    {
        None,
        Start,
        End,
        Center,
        RadiusX,
        RadiusY,
        Rotation,
        Feather
    };
    // 목적: canonical pixel edge를 현재 camera에 투영
    // 입력: point: canonical pixel edge
    // 출력: widget 좌표
    [[nodiscard]] QPointF toWidget(const QPointF& point) const;
    // 목적: widget pointer를 canonical pixel edge로 역변환
    // 입력: point: widget 좌표
    // 출력: clamp하지 않은 canonical 좌표
    [[nodiscard]] QPointF toCanonical(const QPointF& point) const;
    // 목적: 현재 shape의 handle 좌표 계산
    // 입력: handle: 선택한 handle
    // 출력: widget 좌표
    [[nodiscard]] QPointF handlePoint(Handle handle) const;
    // 목적: feather 경계값의 겹침을 피하는 DIP offset 계산
    // 입력: 없음
    // 출력: paint와 pointer 역변환이 공유하는 widget offset
    [[nodiscard]] QPointF featherOffset() const;
    // 목적: pointer를 DIP 단위 handle hit-test로 선택
    // 입력: point: widget pointer
    // 출력: handle 또는 None
    [[nodiscard]] Handle handleAt(const QPointF& point) const;
    // 목적: drag 시작값과 현재 pointer에서 geometry patch 조립
    // 입력: point: canonical pointer
    // 출력: 다른 shape parameter를 보존한 geometry
    [[nodiscard]] core::types::LocalMaskGeometry draggedGeometry(const QPointF& point) const;

    PreviewWidget* m_preview;
    std::optional<core::client::PreviewFrameProjection> m_projection;
    std::optional<core::types::LocalExposureMask> m_mask;
    core::types::LocalMaskGeometry m_dragStartGeometry;
    QPointF m_dragStartPoint;
    Handle m_handle{Handle::None};
    bool m_editable{false};
};

}  // namespace flexraw::ui::editor
