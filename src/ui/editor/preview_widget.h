#pragma once

#include <optional>

#include <QImage>
#include <QLabel>
#include <QPointF>
#include <QRectF>
#include <QSize>

class QKeyEvent;
class QMouseEvent;
class QPainter;
class QVariantAnimation;
class QWheelEvent;

#include "normalized_crop.h"
#include "preview_hard_clipping_map.h"
#include "preview_presentation_client.h"

namespace flexraw::ui::editor
{

class PreviewWidget : public QLabel
{
    Q_OBJECT

public:
    enum class ComparisonDisplayMode
    {
        After,
        Split,
        Before,
    };

    // 목적: 중앙 preview 영역 표시를 위한 widget 초기화
    // 입력: parent: Qt 부모 widget
    // 출력: 초기화된 PreviewWidget 객체
    explicit PreviewWidget(QWidget* parent = nullptr);

    // 목적: 표시할 preview 이미지를 저장하고 widget 크기에 맞춰 렌더링
    // 입력: image: 표시 raster, projection: 받은 optional canonical descriptor
    // 출력: 없음
    void showPreview(const QImage& image,
                     std::optional<core::client::PreviewFrameProjection> projection = std::nullopt);

    // 목적: pending pixels를 지우되 camera와 같은 basis의 tool draft 보존
    // 입력: crop: Crop consumer pixels를 보류할지 여부
    // 출력: 오래된 pixels/detail은 숨기고 logical camera 유지
    void suspendPreview(bool crop = false);

    // 목적: Crop session을 재시작하지 않고 pixels와 받은 projection만 교체
    // 입력: image: monitor-presented raster, projection: optional canonical descriptor
    // 출력: same-basis camera·pointer·draft를 보존한 화면
    void replaceCropPreviewPixels(const QImage& image,
                                  std::optional<core::client::PreviewFrameProjection> projection = std::nullopt);

    // 목적: 저해상도 Interactive raster만 교체하고 기존 logical projection geometry 유지
    // 입력: image: 표시할 Interactive 또는 재투영된 QImage 값
    // 출력: 최근 Final 기준 Fit/Zoom/Pan을 유지한 화면 갱신
    void replacePreviewPixels(const QImage& image);

    // 목적: preview 대신 사용자에게 상태 또는 오류 메시지 표시
    // 입력: message: 표시할 user-facing 메시지
    // 출력: 없음
    void showMessage(const QString& message);

    // 목적: 현재 Preview frame을 widget 전체에 맞게 표시하고 Pan을 초기화
    // 입력: 없음
    // 출력: 없음
    void fitToWindow();

    // 목적: current Final source 픽셀을 화면의 물리 픽셀과 1:1로 표시
    // 입력: 없음
    // 출력: source geometry가 있으면 bounded detail 요청과 source projection 시작
    void showSourcePixelsAt100Percent();

    // 목적: current Final frame identity와 source pixel geometry를 Preview camera에 연결
    // 입력: requestId: active Normal/Crop Final ID, geometry: parent-local 크기, parent: optional exact descriptor
    // 출력: source projection 중이면 현재 visible region 재요청
    void setSourcePixelReference(core::client::PreviewRequestId requestId,
                                 const core::client::PreviewSourceGeometry& geometry,
                                 std::optional<core::client::PreviewExactDetailParent> parent = std::nullopt);

    // 목적: accepted parent만 보류하고 physical/manual camera 유지
    // 입력: 없음
    // 출력: detail 요청 권한과 retained child만 해제
    void suspendSourcePixelReference();

    // 목적: current Final identity와 source detail presentation을 폐기
    // 입력: 없음
    // 출력: active detail command 해제와 Standard Preview projection 복귀
    void clearSourcePixelReference();

    // 목적: source pixel 좌표계의 bounded detail raster를 current camera 위에 합성
    // 입력: image: native raster, region: parent-local 범위, projection: optional absolute canonical child descriptor
    // 출력: 유효한 detail을 저장하고 화면 갱신
    void setSourceDetailPreview(const QImage& image,
                                const core::client::PreviewSourceRegion& region,
                                std::optional<core::client::PreviewFrameProjection> projection = std::nullopt);

    // 목적: late child를 monitor slot에 보관하기 전에 현재 camera 요청과 대조
    // 입력: parent ID/region/exact parent/projection: 받은 child descriptor
    // 출력: 현재 요청한 동일 child이면 true
    [[nodiscard]] bool acceptsSourceDetail(core::client::PreviewRequestId sourceId,
                                           const core::client::PreviewSourceRegion& region,
                                           const std::optional<core::client::PreviewExactDetailParent>& parent,
                                           const std::optional<core::client::PreviewFrameProjection>& projection) const;

    // 목적: monitor profile 재투영 뒤 retained detail raster pixel만 교체
    // 입력: image: 기존 detail region과 같은 크기의 monitor-presented raster
    // 출력: region과 camera를 유지한 화면 갱신
    void replaceSourceDetailPixels(const QImage& image);

    // 목적: retained source detail raster만 폐기하고 current source camera 유지
    // 입력: 없음
    // 출력: Standard Preview fallback으로 화면 갱신
    void clearSourceDetailPreview();

    // 목적: monitor DPR 변경 뒤 physical 100% scale과 visible source region 재계산
    // 입력: 없음
    // 출력: physical mode이면 scale 갱신과 bounded detail 재요청
    void refreshSourcePixelProjection();

    // 목적: source pixel coordinate camera 활성 여부 조회
    // 입력: 없음
    // 출력: source geometry를 projection reference로 사용하면 true
    [[nodiscard]] bool isSourcePixelProjectionActive() const noexcept;

    // 목적: current source region과 일치하는 detail raster 보유 여부 조회
    // 입력: 없음
    // 출력: fallback 위에 합성 가능한 detail이 있으면 true
    [[nodiscard]] bool hasSourceDetailPreview() const noexcept;

    // 목적: 현재 표시 배율을 중심점 기준으로 한 단계 확대
    // 입력: 없음
    // 출력: 없음
    void zoomIn();

    // 목적: 현재 표시 배율을 중심점 기준으로 한 단계 축소
    // 입력: 없음
    // 출력: 없음
    void zoomOut();

    // 목적: drawer가 가리지 않는 viewport를 Preview camera의 표시 영역으로 적용
    // 입력: viewport: widget 좌표의 목표 표시 영역, transitionDurationMs: camera 보간 시간
    // 출력: Product Preview 재요청 없이 현재 frame의 Fit/Zoom/Pan projection 갱신
    void setPresentationViewport(const QRectF& viewport, int transitionDurationMs = 0);

    // 목적: custom drawer viewport를 해제하고 widget 전체를 camera 표시 영역으로 복원
    // 입력: 없음
    // 출력: 현재 Fit/Zoom/Pan mode를 보존한 전체 viewport projection
    void clearPresentationViewport();

    // 목적: 진행 중인 camera 보간을 현재 목표 terminal로 즉시 완료
    // 입력: 없음
    // 출력: interruption 또는 resize 뒤 일관된 terminal projection
    void completePresentationTransition();

    // 목적: 현재 Preview camera가 사용하는 유효 표시 영역 조회
    // 입력: 없음
    // 출력: widget 좌표의 full 또는 drawer 제외 viewport
    [[nodiscard]] QRectF presentationViewport() const noexcept;

    // 목적: 현재 Preview camera가 Fit mode인지 조회
    // 입력: 없음
    // 출력: Fit이면 true, manual/100%면 false
    [[nodiscard]] bool isFitToWindow() const noexcept;

    // 목적: Fit 또는 manual/100% camera의 현재 표시 배율 조회
    // 입력: 없음
    // 출력: image pixel에서 widget 논리 pixel로의 배율
    [[nodiscard]] qreal presentationScale() const;

    // 목적: 현재 logical projection reference가 차지하는 widget rectangle 조회
    // 입력: 없음
    // 출력: animation을 포함한 현재 image 표시 rectangle
    [[nodiscard]] QRectF presentationImageRect() const;

    // 목적: 같은 사진의 기본 Develop Preview를 비교용 frame으로 저장
    // 입력: image: owner가 전달한 Before frame
    // 출력: 같은 Fit/Zoom/Pan 변환으로 화면 갱신
    void setComparisonPreview(const QImage& image);

    // 목적: Before 자신의 기본 geometry를 After와 분리해 보존
    // 입력: projection: Before frame이 제공한 descriptor
    // 출력: 비교 pixels는 자신의 aspect로 표시
    void setComparisonProjection(std::optional<core::client::PreviewFrameProjection> projection);

    // 목적: 비교 frame과 pointer 상태 폐기
    // 입력: 없음
    // 출력: After frame 표시 유지
    void clearComparisonPreview();

    // 목적: After·Before·분할 표시 mode 선택
    // 입력: mode: Qt view에만 속한 표시 상태
    // 출력: 화면 갱신
    void setComparisonDisplayMode(ComparisonDisplayMode mode);

    // 목적: current Final Preview geometry의 hard clipping 위치를 색 overlay raster로 투영
    // 입력: map: checked None/Shadow/Highlight pixel 분류 map
    // 출력: 같은 geometry의 transparent/blue/red overlay 저장과 화면 갱신
    void setHardClippingOverlay(const core::client::PreviewHardClippingMap& map);

    // 목적: current Final Preview에 종속된 hard clipping overlay data 폐기
    // 입력: 없음
    // 출력: overlay를 제거하고 기본 Preview 다시 표시
    void clearHardClippingOverlay();

    // 목적: GUI-owned hard clipping overlay 표시 선택 적용
    // 입력: enabled: View action의 checked 상태
    // 출력: Product state 변경 없이 overlay 표시와 접근성 설명 갱신
    void setHardClippingOverlayEnabled(bool enabled);

    // 목적: hard clipping overlay View toggle 상태 조회
    // 입력: 없음
    // 출력: 사용자가 overlay 표시를 요청했으면 true
    [[nodiscard]] bool isHardClippingOverlayEnabled() const noexcept;

    // 목적: current Final Preview의 checked hard clipping overlay 보유 여부 조회
    // 입력: 없음
    // 출력: 유효한 overlay raster가 있으면 true
    [[nodiscard]] bool hasHardClippingOverlay() const noexcept;

    // 목적: current camera에서 hard clipping overlay가 실제 합성되는지 조회
    // 입력: 없음
    // 출력: toggle·map·crop 조건을 모두 만족하면 true
    [[nodiscard]] bool isHardClippingOverlayVisible() const noexcept;

    // 목적: current Develop이 적용된 full-frame image 위에서 crop 편집 presentation 시작
    // 입력: image: orientation 적용 full-frame Preview, committedCrop: 현재 Product crop
    // 출력: transient draft와 pointer state가 초기화된 crop 편집 mode
    void beginCropEditing(const QImage& image,
                          const core::types::NormalizedCrop& committedCrop,
                          std::optional<core::client::PreviewFrameProjection> projection = std::nullopt);

    // 목적: crop 편집 image, overlay와 pointer state를 폐기하고 일반 Preview로 복귀
    // 입력: 없음
    // 출력: committed Product state는 변경하지 않음
    void endCropEditing();

    // 목적: crop 편집 presentation 활성 여부 조회
    // 입력: 없음
    // 출력: full-frame source와 transient draft가 활성화됐으면 true
    [[nodiscard]] bool isCropEditing() const noexcept;

    // 목적: 현재 GUI-owned transient crop rectangle 조회
    // 입력: 없음
    // 출력: orientation 적용 full-frame 기준 normalized crop
    [[nodiscard]] core::types::NormalizedCrop cropDraft() const noexcept;

    // 목적: active crop session의 transient draft를 full-frame identity로 reset
    // 입력: 없음
    // 출력: Product state 변경 없이 overlay 갱신
    void resetCropDraft();

signals:
    // 목적: overlay가 camera 변경 뒤 같은 painted target을 소비하도록 통지
    // 입력: 없음
    // 출력: GUI-local redraw 요청
    void presentationGeometryChanged();

    // 목적: 실제 preview viewport 크기 변경을 frontend adapter에 전달
    // 입력: size: layout 적용 후 새 widget 크기
    // 출력: 없음
    void viewportSizeChanged(const QSize& size);

    // 목적: Enter 입력을 명시적 crop Apply 요청으로 전달
    // 입력: 없음
    // 출력: GUI consumer가 current draft를 commit하고 session 종료
    void cropApplyRequested();

    // 목적: Escape 입력으로 현재 crop editing session 취소 요청
    // 입력: 없음
    // 출력: GUI consumer가 Core crop-edit source를 해제
    void cropEditingCancelled();

    // 목적: GUI camera의 visible source region을 bounded detail command로 전달
    // 입력: sourceFrameRequestId: current Final identity, region: crop-local source pixel 범위
    // 출력: MainWindow가 Product Contract command를 실행
    void sourceDetailRequested(core::client::PreviewRequestId sourceFrameRequestId,
                               core::client::PreviewSourceRegion region);

    // 목적: source projection 종료를 active detail command 해제로 전달
    // 입력: 없음
    // 출력: MainWindow가 retained detail lifecycle 해제
    void sourceDetailCleared();

protected:
    // 목적: widget 크기 변경 시 현재 preview 이미지를 다시 scale
    // 입력: event: Qt resize event
    // 출력: 없음
    void resizeEvent(QResizeEvent* event) override;

    // 목적: 확대된 Preview frame을 왼쪽 버튼으로 Pan 시작
    // 입력: event: pointer 위치와 버튼
    // 출력: 없음
    void mousePressEvent(QMouseEvent* event) override;

    // 목적: 드래그 이동량만큼 Preview frame의 표시 위치 갱신
    // 입력: event: pointer 위치와 버튼 상태
    // 출력: 없음
    void mouseMoveEvent(QMouseEvent* event) override;

    // 목적: 왼쪽 버튼 해제 시 Preview Pan 종료
    // 입력: event: pointer 버튼 상태
    // 출력: 없음
    void mouseReleaseEvent(QMouseEvent* event) override;

    // 목적: pointer 위치를 고정한 채 휠로 Preview frame 확대 또는 축소
    // 입력: event: 휠 위치와 회전량
    // 출력: 없음
    void wheelEvent(QWheelEvent* event) override;

    // 목적: crop editing 중 Enter와 Escape를 Apply 또는 cancel command로 변환
    // 입력: event: keyboard 입력
    // 출력: Enter이면 Apply, Escape이면 cancel signal, 그 외 QLabel 기본 처리
    void keyPressEvent(QKeyEvent* event) override;

private:
    enum class CropDragMode
    {
        None,
        Create,
        Move,
        Left,
        Top,
        Right,
        Bottom,
        TopLeft,
        TopRight,
        BottomLeft,
        BottomRight,
    };

    // 목적: 일반 Preview와 crop-edit full-frame 중 현재 화면 source 선택
    // 입력: 없음
    // 출력: crop editing이면 full-frame image, 아니면 일반 Preview image
    [[nodiscard]] const QImage& activeImage() const noexcept;

    // 목적: active raster와 독립적으로 Fit/Zoom/Pan 계산에 사용할 logical image 크기 선택
    // 입력: 없음
    // 출력: crop editing image 또는 최근 Final projection reference 크기
    [[nodiscard]] QSize activeProjectionSize() const noexcept;

    // 목적: current source camera에서 viewport와 겹치는 bounded source pixel 범위 계산
    // 입력: 없음
    // 출력: 요청 가능하면 최대 4096x4096 region, 아니면 nullopt
    [[nodiscard]] std::optional<core::client::PreviewSourceRegion> visibleSourceDetailRegion() const;

    // 목적: retained detail region을 current source projection의 widget rectangle로 변환
    // 입력: imageTarget: full source geometry의 widget rectangle
    // 출력: detail raster를 합성할 widget rectangle
    [[nodiscard]] QRectF sourceDetailTargetRect(const QRectF& imageTarget) const;

    // 목적: Before의 독립 logical geometry로 painted rectangle 선택
    // 입력: 없음
    // 출력: 자체 Fit 또는 현재 canonical manual scale의 비교 rectangle
    [[nodiscard]] QRectF comparisonTargetRect() const;

    // 목적: current source camera region 변화와 Product detail command를 중복 없이 동기화
    // 입력: 없음
    // 출력: 새 region request 또는 기존 command clear signal
    void updateSourceDetailRequest();

    // 목적: camera를 유지하면서 child pixels와 detail command만 해제
    // 입력: 없음
    // 출력: retained child와 dedup state 정리
    void deactivateDetailRequest();

    // 목적: source projection과 detail command state를 종료하고 Standard reference로 복귀
    // 입력: 없음
    // 출력: retained detail 폐기와 필요 시 clear signal
    void deactivateSourcePixelProjection();

    // 목적: widget 안에 전체 Preview frame이 들어가는 표시 배율 계산
    // 입력: 없음
    // 출력: 논리 pixel 단위의 Fit 배율
    [[nodiscard]] qreal fitScale() const;

    // 목적: 현재 Fit 또는 사용자 지정 Preview frame 표시 배율 반환
    // 입력: 없음
    // 출력: 논리 pixel 단위의 표시 배율
    [[nodiscard]] qreal displayScale() const;

    // 목적: animation override를 제외한 현재 camera state의 image rectangle 계산
    // 입력: 없음
    // 출력: active image가 없으면 빈 rectangle
    [[nodiscard]] QRectF unanimatedImageTargetRect() const;

    // 목적: 요청된 drawer viewport를 현재 widget bounds 안의 유효 rectangle로 제한
    // 입력: viewport: widget 좌표의 후보 표시 영역
    // 출력: 최소 1x1인 widget 내부 rectangle
    [[nodiscard]] QRectF normalizedPresentationViewport(const QRectF& viewport) const;

    // 목적: 확대된 frame의 중심 오프셋을 빈 영역이 나타나지 않는 범위로 제한
    // 입력: 없음
    // 출력: 제한된 m_panOffset
    void constrainPan();

    // 목적: 현재 Fit/Zoom/Pan을 적용한 image의 widget 좌표 rectangle 계산
    // 입력: 없음
    // 출력: active image가 없으면 빈 rectangle
    [[nodiscard]] QRectF imageTargetRect() const;

    // 목적: normalized draft를 현재 image target의 widget 좌표로 변환
    // 입력: 없음
    // 출력: overlay와 handle hit-test에 사용하는 rectangle
    [[nodiscard]] QRectF cropTargetRect() const;

    // 목적: widget pointer를 orientation 적용 image의 normalized 좌표로 변환
    // 입력: position: widget 좌표
    // 출력: 각 축이 [0, 1]로 clamp된 image 좌표
    [[nodiscard]] QPointF normalizedCropPoint(const QPointF& position) const;

    // 목적: pointer 위치에서 resize handle, crop 이동 또는 새 rectangle gesture 선택
    // 입력: position: widget 좌표
    // 출력: crop 편집 drag mode
    [[nodiscard]] CropDragMode cropDragModeAt(const QPointF& position) const;

    // 목적: crop editing pointer press를 transient gesture로 시작
    // 입력: event: pointer 위치와 button
    // 출력: event를 crop tool이 소비했으면 true
    [[nodiscard]] bool handleCropMousePress(QMouseEvent* event);

    // 목적: active crop gesture의 normalized draft 갱신
    // 입력: event: pointer 위치와 button state
    // 출력: event를 crop tool이 소비했으면 true
    [[nodiscard]] bool handleCropMouseMove(QMouseEvent* event);

    // 목적: active crop gesture를 valid normalized crop으로 완료
    // 입력: event: pointer 위치와 button
    // 출력: event를 crop tool이 소비했으면 true
    [[nodiscard]] bool handleCropMouseRelease(QMouseEvent* event);

    // 목적: drag mode와 pointer 위치를 최소 1 source pixel 이상의 normalized crop으로 clamp
    // 입력: position: 현재 widget pointer 좌표
    // 출력: m_cropDraft 갱신
    void updateCropDraft(const QPointF& position);

    // 목적: active image 위에 crop 외부 mask, border와 8개 handle 표시
    // 입력: painter: Preview canvas painter, imageTarget: 현재 image widget rectangle
    // 출력: painter에 transient crop overlay 추가
    void drawCropOverlay(QPainter& painter, const QRectF& imageTarget) const;

    // 목적: hard clipping overlay 상태를 Preview 접근성 설명에 반영
    // 입력: 없음
    // 출력: toggle과 Final map availability를 설명하는 localized text 갱신
    void updateHardClippingAccessibility();

    // 목적: anchor 아래의 Preview frame 위치를 유지하면서 표시 배율 갱신
    // 입력: factor: 현재 배율에 곱할 값, anchor: widget 좌표
    // 출력: 없음
    void zoomBy(qreal factor, const QPointF& anchor);

    // 목적: Pan 가능 여부에 따라 pointer 모양 갱신
    // 입력: 없음
    // 출력: 없음
    void updatePanCursor();

    // 목적: 저장된 Preview frame을 Fit/Zoom/Pan 상태로 viewport에 그려 표시
    // 입력: 없음
    // 출력: 없음
    void updatePreviewPixmap();

    QImage m_image;
    QImage m_comparisonImage;
    QImage m_cropEditingImage;
    QImage m_hardClippingOverlay;
    QImage m_sourceDetailImage;
    QSize m_projectionReferenceSize;
    QSize m_cropProjectionSize;
    std::optional<core::client::PreviewFrameProjection> m_normalProjection;
    std::optional<core::client::PreviewFrameProjection> m_cropProjection;
    std::optional<core::client::PreviewFrameProjection> m_comparisonProjection;
    std::optional<core::client::PreviewFrameProjection> m_detailProjection;
    std::optional<core::client::PreviewExactDetailParent> m_exactParent;
    std::optional<core::client::PreviewRequestId> m_sourceFrameRequestId;
    std::optional<core::client::PreviewSourceGeometry> m_sourceGeometry;
    std::optional<core::client::PreviewSourceRegion> m_sourceDetailRegion;
    std::optional<core::client::PreviewSourceRegion> m_requestedSourceDetailRegion;
    core::types::NormalizedCrop m_cropDraft;
    core::types::NormalizedCrop m_cropDragStart;
    QPointF m_cropDragAnchor;
    qreal m_zoomScale{1.0};
    QPointF m_panOffset;
    QPointF m_lastPanPosition;
    QVariantAnimation* m_projectionAnimation{nullptr};
    QRectF m_projectionViewport;
    QRectF m_projectionStartTarget;
    QRectF m_projectionEndTarget;
    qreal m_projectionProgress{1.0};
    qreal m_splitFraction{0.5};
    ComparisonDisplayMode m_comparisonMode{ComparisonDisplayMode::After};
    CropDragMode m_cropDragMode{CropDragMode::None};
    bool m_isDraggingSplit{false};
    bool m_isHoveringSplit{false};
    bool m_isHoldingBefore{false};
    bool m_fitToWindow{true};
    bool m_usesPresentationViewport{false};
    bool m_projectionAnimating{false};
    bool m_isPanning{false};
    bool m_cropEditing{false};
    bool m_hardClippingOverlayEnabled{false};
    bool m_sourcePixelProjection{false};
    bool m_sourcePhysicalScale{false};
    bool m_sourceDetailCommandActive{false};
    bool m_isUpdatingPixmap{false};
};

}  // namespace flexraw::ui::editor
