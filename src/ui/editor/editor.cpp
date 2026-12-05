#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPixmap>
#include <QResizeEvent>
#include <QScopedValueRollback>
#include <QVariantAnimation>
#include <QWheelEvent>

#include "preview_camera_projection.h"
#include "preview_widget.h"

namespace flexraw::ui::editor
{
namespace
{

constexpr qreal CropHandleRadius = 6.0;
constexpr qreal CropHandleSize = 8.0;

// 목적: anchor/current 좌표를 bounds 안의 최소 길이 interval로 정규화
// 입력: anchor/current: normalized edge 후보, minimum: source 1 pixel에 해당하는 최소 길이
// 출력: [0, 1] 안의 ordered interval
[[nodiscard]] std::pair<double, double> cropInterval(double anchor, double current, double minimum)
{
    double lower = std::min(anchor, current);
    double upper = std::max(anchor, current);
    if (upper - lower >= minimum)
    {
        return {lower, upper};
    }
    if (current >= anchor)
    {
        upper = std::min(1.0, lower + minimum);
        lower = std::max(0.0, upper - minimum);
    }
    else
    {
        lower = std::max(0.0, upper - minimum);
        upper = std::min(1.0, lower + minimum);
    }
    return {lower, upper};
}

}  // namespace

// 목적: 중앙 preview 영역 표시를 위한 widget 초기화
// 입력: parent: Qt 부모 widget
// 출력: 초기화된 PreviewWidget 객체
PreviewWidget::PreviewWidget(QWidget* parent) : QLabel(parent)
{
    setAlignment(Qt::AlignCenter);
    setMinimumSize(320, 240);
    setWordWrap(true);
    setMouseTracking(true);
    setFocusPolicy(Qt::StrongFocus);
    setToolTip(tr("Use the wheel to zoom. When cropping, drag with the right mouse button to pan; when comparing, "
                  "hold it to view Before."));
    m_projectionAnimation = new QVariantAnimation(this);
    m_projectionAnimation->setStartValue(0.0);
    m_projectionAnimation->setEndValue(1.0);
    m_projectionAnimation->setEasingCurve(QEasingCurve::OutCubic);
    connect(m_projectionAnimation, &QVariantAnimation::valueChanged, this, [this](const QVariant& value) {
        m_projectionProgress = value.toReal();
        updatePreviewPixmap();
    });
    connect(m_projectionAnimation, &QVariantAnimation::finished, this, [this] {
        m_projectionAnimating = false;
        m_projectionProgress = 1.0;
        updatePreviewPixmap();
        updateSourceDetailRequest();
    });
    updateHardClippingAccessibility();
}

// 목적: 표시할 preview 이미지를 저장하고 widget 크기에 맞춰 렌더링
// 입력: image: 표시할 QImage 값
// 출력: 없음
void PreviewWidget::showPreview(const QImage& image, std::optional<core::client::PreviewFrameProjection> projection)
{
    if (projection && !isDisplayableProjection(*projection))
    {
        suspendPreview();
        return;
    }
    const QSize previousProjectionSize = m_projectionReferenceSize;
    const bool changedBasis = m_normalProjection && !sameCameraProjection(m_normalProjection, projection);
    const QSize nextSize = projection ? QSize{static_cast<int>(projection->canonicalRegion.width),
                                              static_cast<int>(projection->canonicalRegion.height)}
                                      : image.size();
    if (!m_cropEditing && (previousProjectionSize.isEmpty() || changedBasis))
    {
        if (changedBasis)
        {
            clearSourcePixelReference();
        }
        m_fitToWindow = true;
        m_panOffset = {};
    }
    else if (!m_cropEditing && !projection && !m_sourcePixelProjection && !m_fitToWindow && !image.isNull() &&
             !previousProjectionSize.isEmpty())
    {
        m_panOffset.setX(m_panOffset.x() * image.width() / previousProjectionSize.width());
        m_panOffset.setY(m_panOffset.y() * image.height() / previousProjectionSize.height());
    }
    m_image = image;
    m_normalProjection = projection;
    m_projectionReferenceSize = nextSize;
    constrainPan();
    setText({});
    updatePreviewPixmap();
}

// 목적: current pixels와 accepted parent를 숨기면서 logical camera·draft 보존
// 입력: crop: 보류할 pixel slot
// 출력: 다음 same-basis replacement까지 오래된 pixels 미표시
void PreviewWidget::suspendPreview(bool crop)
{
    if (crop)
    {
        m_cropEditingImage = {};
    }
    else
    {
        m_image = {};
        clearHardClippingOverlay();
    }
    if (crop == m_cropEditing)
    {
        suspendSourcePixelReference();
        setPixmap({});
    }
}

// 목적: crop tool 시작과 pixels replacement를 분리
// 입력: image와 기존 basis의 optional projection
// 출력: pointer·draft·camera를 보존한 crop pixels
void PreviewWidget::replaceCropPreviewPixels(const QImage& image,
                                             std::optional<core::client::PreviewFrameProjection> projection)
{
    if (!m_cropEditing || (projection && !isDisplayableProjection(*projection)))
    {
        return;
    }
    if (projection && m_cropProjection && !sameCameraProjection(projection, m_cropProjection))
    {
        return;
    }
    m_cropEditingImage = image;
    if (projection)
    {
        m_cropProjection = projection;
        m_cropProjectionSize = {static_cast<int>(projection->canonicalRegion.width),
                                static_cast<int>(projection->canonicalRegion.height)};
    }
    constrainPan();
    updatePreviewPixmap();
}

// 목적: 저해상도 Interactive raster만 교체하고 기존 logical projection geometry 유지
// 입력: image: 표시할 Interactive 또는 재투영된 QImage 값
// 출력: 최근 Final 기준 Fit/Zoom/Pan을 유지한 화면 갱신
void PreviewWidget::replacePreviewPixels(const QImage& image)
{
    if (m_projectionReferenceSize.isEmpty() && !image.isNull())
    {
        m_projectionReferenceSize = image.size();
    }
    m_image = image;
    constrainPan();
    setText({});
    updatePreviewPixmap();
}

// 목적: preview 대신 사용자에게 상태 또는 오류 메시지 표시
// 입력: message: 표시할 user-facing 메시지
// 출력: 없음
void PreviewWidget::showMessage(const QString& message)
{
    deactivateSourcePixelProjection();
    m_image = {};
    m_comparisonImage = {};
    m_cropEditingImage = {};
    m_hardClippingOverlay = {};
    m_projectionReferenceSize = {};
    m_normalProjection.reset();
    m_cropProjection.reset();
    m_cropProjectionSize = {};
    m_comparisonProjection.reset();
    m_comparisonMode = ComparisonDisplayMode::After;
    m_cropDragMode = CropDragMode::None;
    m_isDraggingSplit = false;
    m_isHoveringSplit = false;
    m_isHoldingBefore = false;
    m_fitToWindow = true;
    m_panOffset = {};
    m_isPanning = false;
    m_cropEditing = false;
    updateHardClippingAccessibility();
    unsetCursor();
    setPixmap({});
    setText(message);
}

// 목적: 현재 Preview frame을 widget 전체에 맞게 표시하고 Pan을 초기화
// 입력: 없음
// 출력: 없음
void PreviewWidget::fitToWindow()
{
    if (activeImage().isNull())
    {
        return;
    }
    deactivateSourcePixelProjection();
    m_fitToWindow = true;
    m_panOffset = {};
    constrainPan();
    updatePreviewPixmap();
}

// 목적: current Final source 픽셀을 화면의 물리 픽셀과 1:1로 표시
// 입력: 없음
// 출력: source geometry가 있으면 bounded detail 요청과 source projection 시작
void PreviewWidget::showSourcePixelsAt100Percent()
{
    if (activeImage().isNull())
    {
        return;
    }
    m_sourcePixelProjection = m_sourceFrameRequestId.has_value() && m_sourceGeometry.has_value();
    m_sourcePhysicalScale = m_sourcePixelProjection;
    m_fitToWindow = false;
    m_zoomScale = 1.0 / devicePixelRatioF();
    m_panOffset = {};
    constrainPan();
    updatePreviewPixmap();
    updateSourceDetailRequest();
}

// 목적: current Final frame identity와 source pixel geometry를 Preview camera에 연결
// 입력: requestId: active Normal/Crop Final ID, geometry: parent-local 크기, parent: optional exact descriptor
// 출력: source projection 중이면 현재 visible region 재요청
void PreviewWidget::setSourcePixelReference(core::client::PreviewRequestId requestId,
                                            const core::client::PreviewSourceGeometry& geometry,
                                            std::optional<core::client::PreviewExactDetailParent> parent)
{
    if (requestId.value == 0 || geometry.width == 0 || geometry.height == 0 ||
        (parent &&
         (!core::client::isValidPreviewExactDetailParent(*parent) || !isDisplayableProjection(parent->projection) ||
          parent->context.requestId != requestId || parent->projection.canonicalRegion.width != geometry.width ||
          parent->projection.canonicalRegion.height != geometry.height)))
    {
        clearSourcePixelReference();
        return;
    }
    const bool changed = m_sourceFrameRequestId != requestId || m_sourceGeometry != geometry || m_exactParent != parent;
    m_sourceFrameRequestId = requestId;
    m_sourceGeometry = geometry;
    m_exactParent = std::move(parent);
    if (!changed)
    {
        return;
    }
    deactivateDetailRequest();
    if (m_sourcePixelProjection)
    {
        constrainPan();
        updatePreviewPixmap();
        updateSourceDetailRequest();
    }
}

// 목적: accepted parent 부재를 source camera 종료와 구분
// 입력: 없음
// 출력: identity/detail만 폐기하고 camera의 scale/pan 유지
void PreviewWidget::suspendSourcePixelReference()
{
    m_sourceFrameRequestId.reset();
    m_exactParent.reset();
    deactivateDetailRequest();
}

// 목적: child pixels와 요청 dedup state만 해제
// 입력: 없음
// 출력: camera를 보존하고 active detail command를 한 번 해제
void PreviewWidget::deactivateDetailRequest()
{
    clearSourceDetailPreview();
    m_detailProjection.reset();
    m_requestedSourceDetailRegion.reset();
    if (m_sourceDetailCommandActive)
    {
        m_sourceDetailCommandActive = false;
        emit sourceDetailCleared();
    }
}

// 목적: current Final identity와 source detail presentation을 폐기
// 입력: 없음
// 출력: active detail command 해제와 Standard Preview projection 복귀
void PreviewWidget::clearSourcePixelReference()
{
    deactivateSourcePixelProjection();
    m_sourceFrameRequestId.reset();
    m_sourceGeometry.reset();
    m_exactParent.reset();
    constrainPan();
    updatePreviewPixmap();
}

// 목적: source pixel 좌표계의 bounded detail raster를 current camera 위에 합성
// 입력: image: native raster, region: parent-local 범위, projection: optional absolute canonical child descriptor
// 출력: 유효한 detail을 저장하고 화면 갱신
void PreviewWidget::setSourceDetailPreview(const QImage& image,
                                           const core::client::PreviewSourceRegion& region,
                                           std::optional<core::client::PreviewFrameProjection> projection)
{
    if (!m_sourcePixelProjection || image.isNull() || image.width() != static_cast<int>(region.width) ||
        image.height() != static_cast<int>(region.height) || m_requestedSourceDetailRegion != region)
    {
        return;
    }
    if (m_exactParent)
    {
        const auto& parent = m_exactParent->projection;
        if (!projection || !isDisplayableProjection(*projection) || projection->projectionId != parent.projectionId ||
            projection->canonicalFullGeometry != parent.canonicalFullGeometry ||
            projection->canonicalRegion != core::types::PixelRect{parent.canonicalRegion.x + region.x,
                                                                  parent.canonicalRegion.y + region.y,
                                                                  region.width,
                                                                  region.height})
        {
            return;
        }
    }
    m_sourceDetailImage = image;
    m_sourceDetailRegion = region;
    m_detailProjection = projection;
    updatePreviewPixmap();
}

// 목적: 모니터 slot 저장 전 child가 현재 요청한 parent/region에 속하는지 검사
// 입력: 받은 parent-local 및 canonical descriptor
// 출력: 현재 native child 요청과 metadata가 일치하면 true
bool PreviewWidget::acceptsSourceDetail(core::client::PreviewRequestId sourceId,
                                        const core::client::PreviewSourceRegion& region,
                                        const std::optional<core::client::PreviewExactDetailParent>& parent,
                                        const std::optional<core::client::PreviewFrameProjection>& projection) const
{
    if (!m_sourcePixelProjection || !m_sourceDetailCommandActive || m_sourceFrameRequestId != sourceId ||
        m_requestedSourceDetailRegion != region || m_exactParent != parent)
    {
        return false;
    }
    if (!parent)
    {
        return !projection;
    }
    const auto& bounds = parent->projection.canonicalRegion;
    return projection && isDisplayableProjection(*projection) && region.x < bounds.width && region.y < bounds.height &&
           region.width <= bounds.width - region.x && region.height <= bounds.height - region.y &&
           projection->projectionId == parent->projection.projectionId &&
           projection->canonicalFullGeometry == parent->projection.canonicalFullGeometry &&
           projection->canonicalRegion ==
               core::types::PixelRect{bounds.x + region.x, bounds.y + region.y, region.width, region.height};
}

// 목적: monitor profile 재투영 뒤 retained detail raster pixel만 교체
// 입력: image: 기존 detail region과 같은 크기의 monitor-presented raster
// 출력: region과 camera를 유지한 화면 갱신
void PreviewWidget::replaceSourceDetailPixels(const QImage& image)
{
    if (!hasSourceDetailPreview() || image.size() != m_sourceDetailImage.size())
    {
        return;
    }
    m_sourceDetailImage = image;
    updatePreviewPixmap();
}

// 목적: retained source detail raster만 폐기하고 current source camera 유지
// 입력: 없음
// 출력: Standard Preview fallback으로 화면 갱신
void PreviewWidget::clearSourceDetailPreview()
{
    if (m_sourceDetailImage.isNull() && !m_sourceDetailRegion.has_value())
    {
        return;
    }
    m_sourceDetailImage = {};
    m_sourceDetailRegion.reset();
    m_detailProjection.reset();
    updatePreviewPixmap();
}

// 목적: monitor DPR 변경 뒤 physical 100% scale과 visible source region 재계산
// 입력: 없음
// 출력: physical mode이면 scale 갱신과 bounded detail 재요청
void PreviewWidget::refreshSourcePixelProjection()
{
    if (!m_sourcePixelProjection)
    {
        return;
    }
    if (m_sourcePhysicalScale)
    {
        m_zoomScale = 1.0 / devicePixelRatioF();
    }
    constrainPan();
    updatePreviewPixmap();
    updateSourceDetailRequest();
}

// 목적: source pixel coordinate camera 활성 여부 조회
// 입력: 없음
// 출력: source geometry를 projection reference로 사용하면 true
bool PreviewWidget::isSourcePixelProjectionActive() const noexcept
{
    return m_sourcePixelProjection;
}

// 목적: current source region과 일치하는 detail raster 보유 여부 조회
// 입력: 없음
// 출력: fallback 위에 합성 가능한 detail이 있으면 true
bool PreviewWidget::hasSourceDetailPreview() const noexcept
{
    return m_sourcePixelProjection && !m_sourceDetailImage.isNull() && m_sourceDetailRegion.has_value();
}

// 목적: 현재 표시 배율을 중심점 기준으로 한 단계 확대
// 입력: 없음
// 출력: 없음
void PreviewWidget::zoomIn()
{
    zoomBy(1.25, presentationViewport().center());
}

// 목적: 현재 표시 배율을 중심점 기준으로 한 단계 축소
// 입력: 없음
// 출력: 없음
void PreviewWidget::zoomOut()
{
    zoomBy(1.0 / 1.25, presentationViewport().center());
}

// 목적: drawer가 가리지 않는 viewport를 Preview camera의 표시 영역으로 적용
// 입력: viewport: widget 좌표의 목표 표시 영역, transitionDurationMs: camera 보간 시간
// 출력: Product Preview 재요청 없이 현재 frame의 Fit/Zoom/Pan projection 갱신
void PreviewWidget::setPresentationViewport(const QRectF& viewport, int transitionDurationMs)
{
    const QRectF startTarget = imageTargetRect();
    m_projectionAnimation->stop();
    m_projectionAnimating = false;
    m_projectionViewport = normalizedPresentationViewport(viewport);
    m_usesPresentationViewport = true;
    constrainPan();
    const QRectF endTarget = unanimatedImageTargetRect();
    if (transitionDurationMs <= 0 || startTarget.isEmpty() || endTarget.isEmpty() || startTarget == endTarget)
    {
        m_projectionProgress = 1.0;
        updatePreviewPixmap();
        updateSourceDetailRequest();
        return;
    }
    m_projectionStartTarget = startTarget;
    m_projectionEndTarget = endTarget;
    m_projectionProgress = 0.0;
    m_projectionAnimating = true;
    m_projectionAnimation->setDuration(transitionDurationMs);
    m_projectionAnimation->start();
}

// 목적: custom drawer viewport를 해제하고 widget 전체를 camera 표시 영역으로 복원
// 입력: 없음
// 출력: 현재 Fit/Zoom/Pan mode를 보존한 전체 viewport projection
void PreviewWidget::clearPresentationViewport()
{
    m_projectionAnimation->stop();
    m_projectionAnimating = false;
    m_projectionProgress = 1.0;
    m_usesPresentationViewport = false;
    constrainPan();
    updatePreviewPixmap();
    updateSourceDetailRequest();
}

// 목적: 진행 중인 camera 보간을 현재 목표 terminal로 즉시 완료
// 입력: 없음
// 출력: interruption 또는 resize 뒤 일관된 terminal projection
void PreviewWidget::completePresentationTransition()
{
    if (!m_projectionAnimating)
    {
        return;
    }
    m_projectionAnimation->stop();
    m_projectionAnimating = false;
    m_projectionProgress = 1.0;
    updatePreviewPixmap();
    updateSourceDetailRequest();
}

// 목적: 현재 Preview camera가 사용하는 유효 표시 영역 조회
// 입력: 없음
// 출력: widget 좌표의 full 또는 drawer 제외 viewport
QRectF PreviewWidget::presentationViewport() const noexcept
{
    return m_usesPresentationViewport ? normalizedPresentationViewport(m_projectionViewport) : QRectF(rect());
}

// 목적: 현재 Preview camera가 Fit mode인지 조회
// 입력: 없음
// 출력: Fit이면 true, manual/100%면 false
bool PreviewWidget::isFitToWindow() const noexcept
{
    return m_fitToWindow;
}

// 목적: Fit 또는 manual/100% camera의 현재 표시 배율 조회
// 입력: 없음
// 출력: image pixel에서 widget 논리 pixel로의 배율
qreal PreviewWidget::presentationScale() const
{
    return displayScale();
}

// 목적: 현재 logical projection reference가 차지하는 widget rectangle 조회
// 입력: 없음
// 출력: animation을 포함한 현재 image 표시 rectangle
QRectF PreviewWidget::presentationImageRect() const
{
    return imageTargetRect();
}

// 목적: 같은 사진의 기본 Develop Preview를 비교용 frame으로 저장
// 입력: image: owner가 전달한 Before frame
// 출력: 같은 Fit/Zoom/Pan 변환으로 화면 갱신
void PreviewWidget::setComparisonPreview(const QImage& image)
{
    if (m_comparisonProjection && !isDisplayableProjection(*m_comparisonProjection))
    {
        return;
    }
    m_comparisonImage = image;
    updatePreviewPixmap();
}

// 목적: Before의 받은 descriptor를 monitor pixel 교체와 독립적으로 보존
// 입력: projection: Before 자신의 canonical geometry
// 출력: 기존 비교 mode를 유지한 자체 aspect
void PreviewWidget::setComparisonProjection(std::optional<core::client::PreviewFrameProjection> projection)
{
    m_comparisonProjection = projection;
    if (projection && !isDisplayableProjection(*projection))
    {
        m_comparisonImage = {};
    }
    updatePreviewPixmap();
}

// 목적: Before를 After의 crop/rotation geometry로 늘이지 않고 표시
// 입력: 없음
// 출력: 현재 mode의 scale/pan에 대응하는 독립 logical rectangle
QRectF PreviewWidget::comparisonTargetRect() const
{
    if (!m_comparisonProjection)
    {
        return imageTargetRect();
    }
    if (!isDisplayableProjection(*m_comparisonProjection))
    {
        return {};
    }
    const auto& region = m_comparisonProjection->canonicalRegion;
    const auto viewport = presentationViewport();
    const auto scale =
        m_fitToWindow ? std::min(viewport.width() / region.width, viewport.height() / region.height) : displayScale();
    const QSizeF extent(region.width * scale, region.height * scale);
    return {viewport.center() + m_panOffset - QPointF(extent.width() / 2, extent.height() / 2), extent};
}

// 목적: 비교 frame과 pointer 상태 폐기
// 입력: 없음
// 출력: After frame 표시 유지
void PreviewWidget::clearComparisonPreview()
{
    m_comparisonImage = {};
    m_comparisonProjection.reset();
    m_isDraggingSplit = false;
    m_isHoveringSplit = false;
    m_isHoldingBefore = false;
    updatePreviewPixmap();
}

// 목적: After·Before·분할 표시 mode 선택
// 입력: mode: Qt view에만 속한 표시 상태
// 출력: 화면 갱신
void PreviewWidget::setComparisonDisplayMode(ComparisonDisplayMode mode)
{
    m_comparisonMode = mode;
    if (mode != ComparisonDisplayMode::Split)
    {
        m_isDraggingSplit = false;
        m_isHoveringSplit = false;
    }
    if (mode == ComparisonDisplayMode::After)
    {
        m_isHoldingBefore = false;
    }
    updatePreviewPixmap();
}

// 목적: current Final Preview geometry의 hard clipping 위치를 색 overlay raster로 투영
// 입력: map: checked None/Shadow/Highlight pixel 분류 map
// 출력: 같은 geometry의 transparent/blue/red overlay 저장과 화면 갱신
void PreviewWidget::setHardClippingOverlay(const core::client::PreviewHardClippingMap& map)
{
    if (map.width() > static_cast<std::uint32_t>(std::numeric_limits<int>::max()) ||
        map.height() > static_cast<std::uint32_t>(std::numeric_limits<int>::max()))
    {
        clearHardClippingOverlay();
        return;
    }

    QImage overlay(static_cast<int>(map.width()), static_cast<int>(map.height()), QImage::Format_ARGB32);
    if (overlay.isNull())
    {
        clearHardClippingOverlay();
        return;
    }
    overlay.fill(Qt::transparent);
    for (std::uint32_t row = 0; row < map.height(); ++row)
    {
        QRgb* const scanLine = reinterpret_cast<QRgb*>(overlay.scanLine(static_cast<int>(row)));
        for (std::uint32_t column = 0; column < map.width(); ++column)
        {
            const core::client::PreviewHardClippingClass classification =
                map.classificationAt(column, row).value_or(core::client::PreviewHardClippingClass::None);
            if (classification == core::client::PreviewHardClippingClass::Shadow)
            {
                scanLine[column] = qRgb(0, 0, 255);
            }
            else if (classification == core::client::PreviewHardClippingClass::Highlight)
            {
                scanLine[column] = qRgb(255, 0, 0);
            }
        }
    }
    m_hardClippingOverlay = std::move(overlay);
    updateHardClippingAccessibility();
    updatePreviewPixmap();
}

// 목적: current Final Preview에 종속된 hard clipping overlay data 폐기
// 입력: 없음
// 출력: overlay를 제거하고 기본 Preview 다시 표시
void PreviewWidget::clearHardClippingOverlay()
{
    if (m_hardClippingOverlay.isNull())
    {
        return;
    }
    m_hardClippingOverlay = {};
    updateHardClippingAccessibility();
    updatePreviewPixmap();
}

// 목적: GUI-owned hard clipping overlay 표시 선택 적용
// 입력: enabled: View action의 checked 상태
// 출력: Product state 변경 없이 overlay 표시와 접근성 설명 갱신
void PreviewWidget::setHardClippingOverlayEnabled(bool enabled)
{
    if (m_hardClippingOverlayEnabled == enabled)
    {
        return;
    }
    m_hardClippingOverlayEnabled = enabled;
    updateHardClippingAccessibility();
    updatePreviewPixmap();
}

// 목적: hard clipping overlay View toggle 상태 조회
// 입력: 없음
// 출력: 사용자가 overlay 표시를 요청했으면 true
bool PreviewWidget::isHardClippingOverlayEnabled() const noexcept
{
    return m_hardClippingOverlayEnabled;
}

// 목적: current Final Preview의 checked hard clipping overlay 보유 여부 조회
// 입력: 없음
// 출력: 유효한 overlay raster가 있으면 true
bool PreviewWidget::hasHardClippingOverlay() const noexcept
{
    return !m_hardClippingOverlay.isNull();
}

// 목적: current camera에서 hard clipping overlay가 실제 합성되는지 조회
// 입력: 없음
// 출력: toggle·map·crop 조건을 모두 만족하면 true
bool PreviewWidget::isHardClippingOverlayVisible() const noexcept
{
    return m_hardClippingOverlayEnabled && !m_cropEditing && !m_hardClippingOverlay.isNull() &&
           m_hardClippingOverlay.size() == m_image.size();
}

// 목적: current Develop이 적용된 full-frame image 위에서 crop 편집 presentation 시작
// 입력: image: orientation 적용 full-frame Preview, committedCrop: 현재 Product crop
// 출력: transient draft와 pointer state가 초기화된 crop 편집 mode
void PreviewWidget::beginCropEditing(const QImage& image,
                                     const core::types::NormalizedCrop& committedCrop,
                                     std::optional<core::client::PreviewFrameProjection> projection)
{
    if (image.isNull() || (projection && !isDisplayableProjection(*projection)))
    {
        endCropEditing();
        return;
    }
    deactivateSourcePixelProjection();
    m_cropEditingImage = image;
    m_cropProjection = projection;
    m_cropProjectionSize = projection ? QSize{static_cast<int>(projection->canonicalRegion.width),
                                              static_cast<int>(projection->canonicalRegion.height)}
                                      : image.size();
    m_cropDraft = core::types::isValidNormalizedCrop(committedCrop) ? committedCrop : core::types::NormalizedCrop{};
    m_cropDragStart = m_cropDraft;
    m_cropDragMode = CropDragMode::None;
    m_cropEditing = true;
    m_fitToWindow = true;
    m_panOffset = {};
    setText({});
    setFocus(Qt::OtherFocusReason);
    updatePreviewPixmap();
}

// 목적: crop 편집 image, overlay와 pointer state를 폐기하고 일반 Preview로 복귀
// 입력: 없음
// 출력: committed Product state는 변경하지 않음
void PreviewWidget::endCropEditing()
{
    if (!m_cropEditing)
    {
        return;
    }
    clearSourcePixelReference();
    m_cropEditingImage = {};
    m_cropProjection.reset();
    m_cropProjectionSize = {};
    m_cropDragMode = CropDragMode::None;
    m_cropEditing = false;
    m_fitToWindow = true;
    m_panOffset = {};
    updatePreviewPixmap();
}

// 목적: crop 편집 presentation 활성 여부 조회
// 입력: 없음
// 출력: full-frame source와 transient draft가 활성화됐으면 true
bool PreviewWidget::isCropEditing() const noexcept
{
    return m_cropEditing;
}

// 목적: 현재 GUI-owned transient crop rectangle 조회
// 입력: 없음
// 출력: orientation 적용 full-frame 기준 normalized crop
core::types::NormalizedCrop PreviewWidget::cropDraft() const noexcept
{
    return m_cropDraft;
}

// 목적: active crop session의 transient draft를 full-frame identity로 reset
// 입력: 없음
// 출력: Product state 변경 없이 overlay 갱신
void PreviewWidget::resetCropDraft()
{
    if (!isCropEditing())
    {
        return;
    }
    m_cropDraft = {};
    m_cropDragStart = m_cropDraft;
    m_cropDragMode = CropDragMode::None;
    updatePreviewPixmap();
}

// 목적: 일반 Preview와 crop-edit full-frame 중 현재 화면 source 선택
// 입력: 없음
// 출력: crop editing이면 full-frame image, 아니면 일반 Preview image
const QImage& PreviewWidget::activeImage() const noexcept
{
    return isCropEditing() ? m_cropEditingImage : m_image;
}

// 목적: active raster와 독립적으로 Fit/Zoom/Pan 계산에 사용할 logical image 크기 선택
// 입력: 없음
// 출력: crop editing image 또는 최근 Final projection reference 크기
QSize PreviewWidget::activeProjectionSize() const noexcept
{
    if (isCropEditing())
    {
        return m_cropProjectionSize;
    }
    if (m_normalProjection)
    {
        return m_projectionReferenceSize;
    }
    if (m_sourcePixelProjection && m_sourceGeometry.has_value())
    {
        return {static_cast<int>(m_sourceGeometry->width), static_cast<int>(m_sourceGeometry->height)};
    }
    return m_projectionReferenceSize.isEmpty() ? m_image.size() : m_projectionReferenceSize;
}

// 목적: current source camera에서 viewport와 겹치는 bounded source pixel 범위 계산
// 입력: 없음
// 출력: 요청 가능하면 최대 4096x4096 region, 아니면 nullopt
std::optional<core::client::PreviewSourceRegion> PreviewWidget::visibleSourceDetailRegion() const
{
    if (!m_sourcePixelProjection || !m_sourceGeometry.has_value() || !m_sourceFrameRequestId.has_value() ||
        m_projectionAnimating)
    {
        return std::nullopt;
    }
    const auto projection =
        m_exactParent ? m_exactParent->projection
                      : core::client::PreviewFrameProjection{1,
                                                             {m_sourceGeometry->width, m_sourceGeometry->height},
                                                             {0, 0, m_sourceGeometry->width, m_sourceGeometry->height}};
    return PreviewProjectionMapping{projection, unanimatedImageTargetRect()}.visibleRegion(presentationViewport());
}

// 목적: retained detail region을 current source projection의 widget rectangle로 변환
// 입력: imageTarget: full source geometry의 widget rectangle
// 출력: detail raster를 합성할 widget rectangle
QRectF PreviewWidget::sourceDetailTargetRect(const QRectF& imageTarget) const
{
    if (!m_sourceGeometry.has_value() || !m_sourceDetailRegion.has_value())
    {
        return {};
    }
    const core::client::PreviewSourceRegion& region = *m_sourceDetailRegion;
    if (m_exactParent && m_detailProjection)
    {
        return PreviewProjectionMapping{m_exactParent->projection, imageTarget}.regionTarget(
            m_detailProjection->canonicalRegion);
    }
    const qreal scaleX = imageTarget.width() / m_sourceGeometry->width;
    const qreal scaleY = imageTarget.height() / m_sourceGeometry->height;
    return {imageTarget.left() + region.x * scaleX,
            imageTarget.top() + region.y * scaleY,
            region.width * scaleX,
            region.height * scaleY};
}

// 목적: current source camera region 변화와 Product detail command를 중복 없이 동기화
// 입력: 없음
// 출력: 새 region request 또는 기존 command clear signal
void PreviewWidget::updateSourceDetailRequest()
{
    const std::optional<core::client::PreviewSourceRegion> region = visibleSourceDetailRegion();
    if (!region.has_value() || !m_sourceFrameRequestId.has_value())
    {
        deactivateDetailRequest();
        return;
    }
    if (m_sourceDetailCommandActive && m_requestedSourceDetailRegion == region)
    {
        return;
    }
    m_sourceDetailCommandActive = true;
    m_requestedSourceDetailRegion = region;
    clearSourceDetailPreview();
    emit sourceDetailRequested(*m_sourceFrameRequestId, *region);
}

// 목적: source projection과 detail command state를 종료하고 Standard reference로 복귀
// 입력: 없음
// 출력: retained detail 폐기와 필요 시 clear signal
void PreviewWidget::deactivateSourcePixelProjection()
{
    m_sourcePixelProjection = false;
    m_sourcePhysicalScale = false;
    m_sourceDetailImage = {};
    m_sourceDetailRegion.reset();
    m_requestedSourceDetailRegion.reset();
    if (m_sourceDetailCommandActive)
    {
        m_sourceDetailCommandActive = false;
        emit sourceDetailCleared();
    }
}

// 목적: widget 크기 변경 시 현재 preview 이미지를 다시 scale
// 입력: event: Qt resize event
// 출력: 없음
void PreviewWidget::resizeEvent(QResizeEvent* event)
{
    QLabel::resizeEvent(event);
    constrainPan();
    updatePreviewPixmap();
    emit viewportSizeChanged(event->size());
    updateSourceDetailRequest();
}

// 목적: 확대된 Preview frame을 왼쪽 버튼으로 Pan 시작
// 입력: event: pointer 위치와 버튼
// 출력: 없음
void PreviewWidget::mousePressEvent(QMouseEvent* event)
{
    if (handleCropMousePress(event))
    {
        return;
    }
    if (isCropEditing() && event->button() == Qt::RightButton)
    {
        m_isPanning = true;
        m_lastPanPosition = event->position();
        updatePanCursor();
        event->accept();
        return;
    }
    if (event->button() == Qt::RightButton && !m_comparisonImage.isNull() &&
        m_comparisonMode != ComparisonDisplayMode::After)
    {
        m_isHoldingBefore = true;
        updatePreviewPixmap();
        event->accept();
        return;
    }
    if (event->button() == Qt::LeftButton && m_comparisonMode == ComparisonDisplayMode::Split &&
        !m_comparisonImage.isNull() && std::abs(event->position().x() - width() * m_splitFraction) <= 8)
    {
        m_isDraggingSplit = true;
        updatePanCursor();
        event->accept();
        return;
    }
    if (event->button() == Qt::LeftButton && cursor().shape() == Qt::OpenHandCursor)
    {
        m_isPanning = true;
        m_lastPanPosition = event->position();
        updatePanCursor();
        event->accept();
        return;
    }
    QLabel::mousePressEvent(event);
}

// 목적: 드래그 이동량만큼 Preview frame의 표시 위치 갱신
// 입력: event: pointer 위치와 버튼 상태
// 출력: 없음
void PreviewWidget::mouseMoveEvent(QMouseEvent* event)
{
    if (handleCropMouseMove(event))
    {
        return;
    }
    if (m_isDraggingSplit && (event->buttons() & Qt::LeftButton))
    {
        m_splitFraction = std::clamp(event->position().x() / width(), 0.0, 1.0);
        updatePreviewPixmap();
        event->accept();
        return;
    }
    m_isHoveringSplit = m_comparisonMode == ComparisonDisplayMode::Split && !m_comparisonImage.isNull() &&
                        std::abs(event->position().x() - width() * m_splitFraction) <= 8;
    updatePanCursor();
    if (m_isPanning && (event->buttons() & (Qt::LeftButton | Qt::RightButton)))
    {
        m_panOffset += event->position() - m_lastPanPosition;
        m_lastPanPosition = event->position();
        constrainPan();
        updatePreviewPixmap();
        event->accept();
        return;
    }
    QLabel::mouseMoveEvent(event);
}

// 목적: 왼쪽 버튼 해제 시 Preview Pan 종료
// 입력: event: pointer 버튼 상태
// 출력: 없음
void PreviewWidget::mouseReleaseEvent(QMouseEvent* event)
{
    if (handleCropMouseRelease(event))
    {
        return;
    }
    if (m_isHoldingBefore && event->button() == Qt::RightButton)
    {
        m_isHoldingBefore = false;
        updatePreviewPixmap();
        event->accept();
        return;
    }
    if (m_isDraggingSplit && event->button() == Qt::LeftButton)
    {
        m_isDraggingSplit = false;
        updatePanCursor();
        event->accept();
        return;
    }
    if (m_isPanning && (event->button() == Qt::LeftButton || event->button() == Qt::RightButton))
    {
        m_isPanning = false;
        updatePanCursor();
        updateSourceDetailRequest();
        event->accept();
        return;
    }
    QLabel::mouseReleaseEvent(event);
}

// 목적: pointer 위치를 고정한 채 휠로 Preview frame 확대 또는 축소
// 입력: event: 휠 위치와 회전량
// 출력: 없음
void PreviewWidget::wheelEvent(QWheelEvent* event)
{
    const qreal delta = event->angleDelta().y() != 0 ? event->angleDelta().y() : event->pixelDelta().y();
    if (activeImage().isNull() || delta == 0)
    {
        event->ignore();
        return;
    }
    zoomBy(std::pow(1.25, delta / 120.0), event->position());
    event->accept();
}

// 목적: crop editing 중 Enter와 Escape를 Apply 또는 cancel command로 변환
// 입력: event: keyboard 입력
// 출력: Enter이면 Apply, Escape이면 cancel signal, 그 외 QLabel 기본 처리
void PreviewWidget::keyPressEvent(QKeyEvent* event)
{
    if (isCropEditing() && (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter))
    {
        emit cropApplyRequested();
        event->accept();
        return;
    }
    if (isCropEditing() && event->key() == Qt::Key_Escape)
    {
        emit cropEditingCancelled();
        event->accept();
        return;
    }
    QLabel::keyPressEvent(event);
}

// 목적: 현재 Fit/Zoom/Pan을 적용한 image의 widget 좌표 rectangle 계산
// 입력: 없음
// 출력: active image가 없으면 빈 rectangle
QRectF PreviewWidget::imageTargetRect() const
{
    if (m_projectionAnimating)
    {
        const qreal remaining = 1.0 - m_projectionProgress;
        return {m_projectionStartTarget.topLeft() * remaining + m_projectionEndTarget.topLeft() * m_projectionProgress,
                m_projectionStartTarget.size() * remaining + m_projectionEndTarget.size() * m_projectionProgress};
    }
    return unanimatedImageTargetRect();
}

// 목적: animation override를 제외한 현재 camera state의 image rectangle 계산
// 입력: 없음
// 출력: active image가 없으면 빈 rectangle
QRectF PreviewWidget::unanimatedImageTargetRect() const
{
    const QSize projectionSize = activeProjectionSize();
    if (projectionSize.isEmpty() || size().isEmpty())
    {
        return {};
    }
    const qreal scale = displayScale();
    const QSizeF imageSize(projectionSize.width() * scale, projectionSize.height() * scale);
    return {presentationViewport().center() - QPointF(imageSize.width() / 2.0, imageSize.height() / 2.0) + m_panOffset,
            imageSize};
}

// 목적: normalized draft를 현재 image target의 widget 좌표로 변환
// 입력: 없음
// 출력: overlay와 handle hit-test에 사용하는 rectangle
QRectF PreviewWidget::cropTargetRect() const
{
    const QRectF target = imageTargetRect();
    return {target.left() + target.width() * m_cropDraft.left,
            target.top() + target.height() * m_cropDraft.top,
            target.width() * (m_cropDraft.right - m_cropDraft.left),
            target.height() * (m_cropDraft.bottom - m_cropDraft.top)};
}

// 목적: widget pointer를 orientation 적용 image의 normalized 좌표로 변환
// 입력: position: widget 좌표
// 출력: 각 축이 [0, 1]로 clamp된 image 좌표
QPointF PreviewWidget::normalizedCropPoint(const QPointF& position) const
{
    const QRectF target = imageTargetRect();
    if (target.isEmpty())
    {
        return {};
    }
    return {std::clamp((position.x() - target.left()) / target.width(), 0.0, 1.0),
            std::clamp((position.y() - target.top()) / target.height(), 0.0, 1.0)};
}

// 목적: pointer 위치에서 resize handle, crop 이동 또는 새 rectangle gesture 선택
// 입력: position: widget 좌표
// 출력: crop 편집 drag mode
PreviewWidget::CropDragMode PreviewWidget::cropDragModeAt(const QPointF& position) const
{
    const QRectF crop = cropTargetRect();
    const auto hits = [&position](const QPointF& handle) {
        return QRectF(handle.x() - CropHandleRadius,
                      handle.y() - CropHandleRadius,
                      CropHandleRadius * 2.0,
                      CropHandleRadius * 2.0)
            .contains(position);
    };
    if (hits(crop.topLeft()))
    {
        return CropDragMode::TopLeft;
    }
    if (hits(crop.topRight()))
    {
        return CropDragMode::TopRight;
    }
    if (hits(crop.bottomLeft()))
    {
        return CropDragMode::BottomLeft;
    }
    if (hits(crop.bottomRight()))
    {
        return CropDragMode::BottomRight;
    }
    if (hits({crop.left(), crop.center().y()}))
    {
        return CropDragMode::Left;
    }
    if (hits({crop.center().x(), crop.top()}))
    {
        return CropDragMode::Top;
    }
    if (hits({crop.right(), crop.center().y()}))
    {
        return CropDragMode::Right;
    }
    if (hits({crop.center().x(), crop.bottom()}))
    {
        return CropDragMode::Bottom;
    }
    if (crop.contains(position) && !core::types::isFullNormalizedCrop(m_cropDraft))
    {
        return CropDragMode::Move;
    }
    return imageTargetRect().contains(position) ? CropDragMode::Create : CropDragMode::None;
}

// 목적: crop editing pointer press를 transient gesture로 시작
// 입력: event: pointer 위치와 button
// 출력: event를 crop tool이 소비했으면 true
bool PreviewWidget::handleCropMousePress(QMouseEvent* event)
{
    if (!isCropEditing() || event->button() != Qt::LeftButton)
    {
        return false;
    }
    m_cropDragMode = cropDragModeAt(event->position());
    if (m_cropDragMode == CropDragMode::None)
    {
        return false;
    }
    m_cropDragStart = m_cropDraft;
    m_cropDragAnchor = normalizedCropPoint(event->position());
    if (m_cropDragMode == CropDragMode::Create)
    {
        updateCropDraft(event->position());
    }
    updatePanCursor();
    updatePreviewPixmap();
    event->accept();
    return true;
}

// 목적: active crop gesture의 normalized draft 갱신
// 입력: event: pointer 위치와 button state
// 출력: event를 crop tool이 소비했으면 true
bool PreviewWidget::handleCropMouseMove(QMouseEvent* event)
{
    if (!isCropEditing() || m_cropDragMode == CropDragMode::None || !(event->buttons() & Qt::LeftButton))
    {
        return false;
    }
    updateCropDraft(event->position());
    updatePreviewPixmap();
    event->accept();
    return true;
}

// 목적: active crop gesture를 valid normalized crop으로 완료
// 입력: event: pointer 위치와 button
// 출력: event를 crop tool이 소비했으면 true
bool PreviewWidget::handleCropMouseRelease(QMouseEvent* event)
{
    if (!isCropEditing() || m_cropDragMode == CropDragMode::None || event->button() != Qt::LeftButton)
    {
        return false;
    }
    updateCropDraft(event->position());
    m_cropDragMode = CropDragMode::None;
    updatePreviewPixmap();
    event->accept();
    return true;
}

// 목적: drag mode와 pointer 위치를 최소 1 source pixel 이상의 normalized crop으로 clamp
// 입력: position: 현재 widget pointer 좌표
// 출력: m_cropDraft 갱신
void PreviewWidget::updateCropDraft(const QPointF& position)
{
    const QImage& image = activeImage();
    if (image.isNull())
    {
        return;
    }
    const QPointF point = normalizedCropPoint(position);
    const double minimumWidth = 1.0 / activeProjectionSize().width();
    const double minimumHeight = 1.0 / activeProjectionSize().height();
    core::types::NormalizedCrop crop = m_cropDragStart;

    if (m_cropDragMode == CropDragMode::Create)
    {
        const auto horizontal = cropInterval(m_cropDragAnchor.x(), point.x(), minimumWidth);
        const auto vertical = cropInterval(m_cropDragAnchor.y(), point.y(), minimumHeight);
        crop = {horizontal.first, vertical.first, horizontal.second, vertical.second};
    }
    else if (m_cropDragMode == CropDragMode::Move)
    {
        const double width = crop.right - crop.left;
        const double height = crop.bottom - crop.top;
        crop.left = std::clamp(m_cropDragStart.left + point.x() - m_cropDragAnchor.x(), 0.0, 1.0 - width);
        crop.top = std::clamp(m_cropDragStart.top + point.y() - m_cropDragAnchor.y(), 0.0, 1.0 - height);
        crop.right = crop.left + width;
        crop.bottom = crop.top + height;
    }
    else
    {
        if (m_cropDragMode == CropDragMode::Left || m_cropDragMode == CropDragMode::TopLeft ||
            m_cropDragMode == CropDragMode::BottomLeft)
        {
            crop.left = std::clamp(point.x(), 0.0, crop.right - minimumWidth);
        }
        if (m_cropDragMode == CropDragMode::Right || m_cropDragMode == CropDragMode::TopRight ||
            m_cropDragMode == CropDragMode::BottomRight)
        {
            crop.right = std::clamp(point.x(), crop.left + minimumWidth, 1.0);
        }
        if (m_cropDragMode == CropDragMode::Top || m_cropDragMode == CropDragMode::TopLeft ||
            m_cropDragMode == CropDragMode::TopRight)
        {
            crop.top = std::clamp(point.y(), 0.0, crop.bottom - minimumHeight);
        }
        if (m_cropDragMode == CropDragMode::Bottom || m_cropDragMode == CropDragMode::BottomLeft ||
            m_cropDragMode == CropDragMode::BottomRight)
        {
            crop.bottom = std::clamp(point.y(), crop.top + minimumHeight, 1.0);
        }
    }
    m_cropDraft = crop;
}

// 목적: active image 위에 crop 외부 mask, border와 8개 handle 표시
// 입력: painter: Preview canvas painter, imageTarget: 현재 image widget rectangle
// 출력: painter에 transient crop overlay 추가
void PreviewWidget::drawCropOverlay(QPainter& painter, const QRectF& imageTarget) const
{
    const QRectF crop = cropTargetRect();
    const QColor mask(0, 0, 0, 150);
    painter.fillRect(QRectF(imageTarget.left(), imageTarget.top(), imageTarget.width(), crop.top() - imageTarget.top()),
                     mask);
    painter.fillRect(
        QRectF(imageTarget.left(), crop.bottom(), imageTarget.width(), imageTarget.bottom() - crop.bottom()), mask);
    painter.fillRect(QRectF(imageTarget.left(), crop.top(), crop.left() - imageTarget.left(), crop.height()), mask);
    painter.fillRect(QRectF(crop.right(), crop.top(), imageTarget.right() - crop.right(), crop.height()), mask);

    painter.setPen(QPen(Qt::white, 1.5));
    painter.setBrush(Qt::NoBrush);
    painter.drawRect(crop);
    painter.setPen(QPen(QColor(255, 255, 255, 150), 1.0));
    painter.drawLine(QPointF(crop.left() + crop.width() / 3.0, crop.top()),
                     QPointF(crop.left() + crop.width() / 3.0, crop.bottom()));
    painter.drawLine(QPointF(crop.left() + crop.width() * 2.0 / 3.0, crop.top()),
                     QPointF(crop.left() + crop.width() * 2.0 / 3.0, crop.bottom()));
    painter.drawLine(QPointF(crop.left(), crop.top() + crop.height() / 3.0),
                     QPointF(crop.right(), crop.top() + crop.height() / 3.0));
    painter.drawLine(QPointF(crop.left(), crop.top() + crop.height() * 2.0 / 3.0),
                     QPointF(crop.right(), crop.top() + crop.height() * 2.0 / 3.0));

    painter.setPen(QPen(Qt::black, 1.0));
    painter.setBrush(Qt::white);
    const QPointF handles[] = {crop.topLeft(),
                               {crop.center().x(), crop.top()},
                               crop.topRight(),
                               {crop.right(), crop.center().y()},
                               crop.bottomRight(),
                               {crop.center().x(), crop.bottom()},
                               crop.bottomLeft(),
                               {crop.left(), crop.center().y()}};
    for (const QPointF& handle : handles)
    {
        painter.drawRect(QRectF(
            handle.x() - CropHandleSize / 2.0, handle.y() - CropHandleSize / 2.0, CropHandleSize, CropHandleSize));
    }
}

// 목적: hard clipping overlay 상태를 Preview 접근성 설명에 반영
// 입력: 없음
// 출력: toggle과 Final map availability를 설명하는 localized text 갱신
void PreviewWidget::updateHardClippingAccessibility()
{
    if (!m_hardClippingOverlayEnabled)
    {
        setAccessibleDescription(tr("Hard clipping overlay is off."));
    }
    else if (m_hardClippingOverlay.isNull())
    {
        setAccessibleDescription(tr("Hard clipping overlay is on and waiting for Final preview analysis."));
    }
    else
    {
        setAccessibleDescription(tr("Hard clipping overlay is on. Hard shadows are blue and hard highlights are red."));
    }
}

// 목적: widget 안에 전체 Preview frame이 들어가는 표시 배율 계산
// 입력: 없음
// 출력: 논리 pixel 단위의 Fit 배율
qreal PreviewWidget::fitScale() const
{
    const QSize projectionSize = activeProjectionSize();
    const QRectF viewport = presentationViewport();
    if (projectionSize.isEmpty() || viewport.isEmpty())
    {
        return 1.0;
    }
    return std::min(viewport.width() / projectionSize.width(), viewport.height() / projectionSize.height());
}

// 목적: 현재 Fit 또는 사용자 지정 Preview frame 표시 배율 반환
// 입력: 없음
// 출력: 논리 pixel 단위의 표시 배율
qreal PreviewWidget::displayScale() const
{
    return m_fitToWindow ? fitScale() : m_zoomScale;
}

// 목적: 요청된 drawer viewport를 현재 widget bounds 안의 유효 rectangle로 제한
// 입력: viewport: widget 좌표의 후보 표시 영역
// 출력: 최소 1x1인 widget 내부 rectangle
QRectF PreviewWidget::normalizedPresentationViewport(const QRectF& viewport) const
{
    const QRectF bounds(rect());
    QRectF normalized = viewport.normalized().intersected(bounds);
    if (normalized.width() < 1.0 || normalized.height() < 1.0)
    {
        return bounds;
    }
    return normalized;
}

// 목적: 확대된 frame의 중심 오프셋을 빈 영역이 나타나지 않는 범위로 제한
// 입력: 없음
// 출력: 제한된 m_panOffset
void PreviewWidget::constrainPan()
{
    const QSize projectionSize = activeProjectionSize();
    if (projectionSize.isEmpty())
    {
        m_panOffset = {};
        return;
    }
    const QRectF viewport = presentationViewport();
    const qreal horizontalTravel =
        std::max<qreal>(0.0, (projectionSize.width() * displayScale() - viewport.width()) / 2.0);
    const qreal verticalTravel =
        std::max<qreal>(0.0, (projectionSize.height() * displayScale() - viewport.height()) / 2.0);
    m_panOffset.setX(std::clamp(m_panOffset.x(), -horizontalTravel, horizontalTravel));
    m_panOffset.setY(std::clamp(m_panOffset.y(), -verticalTravel, verticalTravel));
}

// 목적: anchor 아래의 Preview frame 위치를 유지하면서 표시 배율 갱신
// 입력: factor: 현재 배율에 곱할 값, anchor: widget 좌표
// 출력: 없음
void PreviewWidget::zoomBy(qreal factor, const QPointF& anchor)
{
    if (activeImage().isNull())
    {
        return;
    }
    const qreal oldScale = displayScale();
    const qreal pixelScale = 1.0 / devicePixelRatioF();
    const qreal scale =
        std::clamp(oldScale * factor, std::min(fitScale(), pixelScale) / 16.0, std::max(fitScale(), pixelScale) * 16.0);
    const QPointF center = presentationViewport().center();
    m_panOffset = (anchor - center) - (anchor - center - m_panOffset) * (scale / oldScale);
    m_zoomScale = scale;
    m_fitToWindow = false;
    m_sourcePhysicalScale = false;
    constrainPan();
    updatePreviewPixmap();
    updateSourceDetailRequest();
}

// 목적: Pan 가능 여부에 따라 pointer 모양 갱신
// 입력: 없음
// 출력: 없음
void PreviewWidget::updatePanCursor()
{
    if (isCropEditing())
    {
        setCursor(m_isPanning                            ? Qt::ClosedHandCursor
                  : m_cropDragMode == CropDragMode::Move ? Qt::SizeAllCursor
                                                         : Qt::CrossCursor);
        return;
    }
    if (m_isDraggingSplit || m_isHoveringSplit)
    {
        setCursor(Qt::SplitHCursor);
        return;
    }
    const QSize projectionSize = activeProjectionSize();
    if (projectionSize.isEmpty() ||
        (projectionSize.width() * displayScale() <= width() && projectionSize.height() * displayScale() <= height()))
    {
        unsetCursor();
        return;
    }
    setCursor(m_isPanning ? Qt::ClosedHandCursor : Qt::OpenHandCursor);
}

// 목적: 저장된 Preview frame을 Fit/Zoom/Pan 상태로 viewport에 그려 표시
// 입력: 없음
// 출력: 없음
void PreviewWidget::updatePreviewPixmap()
{
    const QImage& image = activeImage();
    if (m_isUpdatingPixmap || size().isEmpty())
    {
        return;
    }
    if (image.isNull())
    {
        setPixmap({});
        emit presentationGeometryChanged();
        return;
    }

    QScopedValueRollback<bool> updatingPixmap(m_isUpdatingPixmap, true);
    const qreal ratio = devicePixelRatioF();
    QPixmap canvas((QSizeF(size()) * ratio).toSize());
    canvas.setDevicePixelRatio(ratio);
    canvas.fill(palette().color(QPalette::Window));
    QPainter painter(&canvas);
    painter.setRenderHint(QPainter::SmoothPixmapTransform);
    const QRectF target = imageTargetRect();
    painter.drawImage(target, image);
    if (hasSourceDetailPreview())
    {
        painter.save();
        painter.setRenderHint(QPainter::SmoothPixmapTransform, false);
        painter.drawImage(sourceDetailTargetRect(target), m_sourceDetailImage);
        painter.restore();
    }
    if (isHardClippingOverlayVisible())
    {
        painter.save();
        painter.setRenderHint(QPainter::SmoothPixmapTransform, false);
        painter.drawImage(target, m_hardClippingOverlay);
        painter.restore();
    }
    if (!m_cropEditing && !m_comparisonImage.isNull() && m_comparisonMode != ComparisonDisplayMode::After)
    {
        painter.save();
        if (m_comparisonMode == ComparisonDisplayMode::Split && !m_isHoldingBefore)
        {
            painter.setClipRect(QRectF(0, 0, width() * m_splitFraction, height()));
        }
        painter.fillRect(rect(), palette().color(QPalette::Window));
        painter.drawImage(comparisonTargetRect(), m_comparisonImage);
        painter.restore();
        if (m_comparisonMode == ComparisonDisplayMode::Split && !m_isHoldingBefore)
        {
            painter.fillRect(QRectF(width() * m_splitFraction - 1, 0, 2, height()), Qt::white);
        }
    }
    if (m_cropEditing)
    {
        drawCropOverlay(painter, target);
    }
    painter.end();
    setPixmap(canvas);
    updatePanCursor();
    emit presentationGeometryChanged();
}

}  // namespace flexraw::ui::editor
