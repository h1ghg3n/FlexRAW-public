#include "local_mask_controller.h"

#include <algorithm>
#include <cmath>

#include <QPointer>
#include <QScopedValueRollback>

#include "local_mask_overlay.h"
#include "preview_camera_projection.h"
#include "preview_widget.h"

namespace flexraw::ui::editor
{
namespace c = core::client;

LocalMaskController::LocalMaskController(c::IEditorClient& editorClient,
                                         c::IEditorStateEventSource& editorEvents,
                                         c::IPreviewPresentationEventSource& previewEvents,
                                         LocalMaskPanel& panel,
                                         LocalMaskOverlay& overlay,
                                         PreviewWidget& preview,
                                         c::IEditorRecipeClient* recipe,
                                         c::IPreviewEditableSourceClient* editable,
                                         c::IPreviewDetailClient* detail,
                                         c::IPreviewPresentationClient* viewport,
                                         QObject* parent)
    : QObject(parent),
      m_editorClient(&editorClient),
      m_recipe(recipe),
      m_editable(editable),
      m_detail(detail),
      m_viewport(viewport),
      m_panel(&panel),
      m_overlay(&overlay),
      m_view(&preview),
      m_editor(editorClient.editorSnapshot())
{
    connect(&panel, &LocalMaskPanel::toolRequested, this, [this](bool enabled) {
        if (!m_hostManagedEntry)
            setToolEnabled(enabled);
    });
    connect(&panel, &LocalMaskPanel::addRequested, this, [this](auto kind) { begin(kind); });
    connect(&panel, &LocalMaskPanel::editRequested, this, [this] { begin(std::nullopt); });
    connect(&panel, &LocalMaskPanel::selectionRequested, this, [this](auto id) {
        if (!m_editor.anyEditActive && !m_editor.localMaskDraft)
        {
            m_selected = id;
            refresh();
        }
    });
    connect(&panel, &LocalMaskPanel::exposureRequested, this, [this](float ev) { (void)update({}, ev); });
    connect(
        &overlay, &LocalMaskOverlay::geometryRequested, this, [this](const auto& shape) { (void)update(shape, {}); });
    connect(&panel, &LocalMaskPanel::applyRequested, this, &LocalMaskController::apply);
    connect(&overlay, &LocalMaskOverlay::applyRequested, this, &LocalMaskController::apply);
    connect(&panel, &LocalMaskPanel::cancelRequested, this, &LocalMaskController::cancel);
    connect(&overlay, &LocalMaskOverlay::cancelRequested, this, &LocalMaskController::cancel);
    connect(
        &panel, &LocalMaskPanel::enabledRequested, this, [this](bool value) { discrete(Action::Enabled, 0, value); });
    connect(&panel, &LocalMaskPanel::deleteRequested, this, [this] { discrete(Action::Delete); });
    connect(&panel, &LocalMaskPanel::moveRequested, this, [this](int delta) { discrete(Action::Move, delta); });
    connect(&panel, &LocalMaskPanel::undoRequested, this, [this] { discrete(Action::Undo); });
    connect(&panel, &LocalMaskPanel::redoRequested, this, [this] { discrete(Action::Redo); });
    connect(&preview, &PreviewWidget::sourceDetailRequested, this, &LocalMaskController::requestDetail);
    connect(&preview, &PreviewWidget::sourceDetailCleared, this, &LocalMaskController::clearDetail);
    connect(&preview, &PreviewWidget::viewportSizeChanged, this, [this](const QSize& size) {
        if (m_entered && m_viewport && size.width() > 0 && size.height() > 0)
        {
            const auto result = m_viewport->setPreviewViewport(
                {{static_cast<std::uint32_t>(size.width()), static_cast<std::uint32_t>(size.height())}});
            if (result.hasError())
                fail(result.error());
        }
        refresh();
    });
    const QPointer<LocalMaskController> guard(this);
    const auto editorSub = editorEvents.subscribeToEditorState([guard](const c::EditorStateEvent& event) {
        if (guard)
            guard->handleEditor(event);
    });
    if (editorSub.hasValue())
        m_editorSubscription = editorSub.value();
    else
        fail(editorSub.error());
    const auto previewSub =
        previewEvents.subscribeToPreviewPresentation([guard](const c::PreviewPresentationEvent& event) {
            if (guard)
                guard->handlePreview(event);
        });
    if (previewSub.hasValue())
        m_previewSubscription = previewSub.value();
    else
        fail(previewSub.error());
    refresh();
}

LocalMaskController::~LocalMaskController()
{
    if (m_editorSubscription)
        m_editorSubscription->unsubscribe();
    if (m_previewSubscription)
        m_previewSubscription->unsubscribe();
    m_editor = m_editorClient->editorSnapshot();
    if (ownsDraft(true))
        (void)m_recipe->cancelLocalMaskEdit(*m_ownSession);
    clearDetail();
    if (m_entered && m_editable && (!m_editor.localMaskDraft || ownsDraft(true)))
        (void)m_editable->setPreviewEditableSource({false});
    releaseView();
    m_overlay->present({}, {}, false);
}

bool LocalMaskController::ownsDraft(bool allowInvalidated) const
{
    return m_recipe && m_ownSession && m_editor.localMaskDraft && m_editor.localMaskDraft->sessionId == *m_ownSession &&
           (allowInvalidated || (!m_editor.localMaskDraft->invalidated && m_editor.maskProjection &&
                                 m_editor.maskProjection->projectionId == m_editor.localMaskDraft->projectionId &&
                                 m_editor.contentRevision == m_editor.localMaskDraft->baseContentRevision &&
                                 m_editor.sourceProcessingAllowed));
}

bool LocalMaskController::openTool()
{
    setToolEnabled(true);
    return m_entered;
}

void LocalMaskController::setHostManagedEntry(bool managed)
{
    m_hostManagedEntry = managed;
}

bool LocalMaskController::finishTool(bool applyDraft)
{
    const auto current = m_editorClient->editorSnapshot();
    if (current.localMaskDraft && (!m_ownSession || current.localMaskDraft->sessionId != *m_ownSession))
    {
        fail({c::ClientErrorCode::Conflict, {}});
        return false;
    }
    if (ownsDraft(true))
    {
        if (applyDraft)
            apply();
        else
            cancel();
        if (m_editor.localMaskDraft)
            return false;
    }
    if (m_entered)
        setToolEnabled(false);
    return !m_entered;
}

LocalMaskReadiness LocalMaskController::readiness() const
{
    const bool entry = m_recipe && m_editable && m_editorSubscription && m_previewSubscription &&
                       m_editorSubscription->isActive() && m_previewSubscription->isActive() && m_seenPreviewEvent &&
                       m_preview.selectedPhotoId == std::optional{m_editor.photoId} && m_editor.hasSelection &&
                       m_editor.sourceProcessingAllowed && m_view->width() > 0 && m_view->height() > 0 &&
                       !m_preview.cropEditing.enabled && !m_preview.comparison.enabled && !m_editor.anyEditActive &&
                       !m_editor.localMaskDraft;
    return {entry,
            m_entered,
            m_parent.has_value(),
            m_entered && entry && m_parent && m_editor.localMaskMutationAvailable,
            ownsDraft(true)};
}

void LocalMaskController::handleEditor(const c::EditorStateEvent& event)
{
    if (m_seenEditorEvent && event.sequence.value <= m_editorSequence)
        return;
    m_seenEditorEvent = true;
    m_editorSequence = event.sequence.value;
    if (event.snapshot != m_editorClient->editorSnapshot())
        return;
    if (event.snapshot.photoId != m_editor.photoId || !event.snapshot.hasSelection)
    {
        m_entered = false;
        m_ownSession.reset();
        m_overlayProjection.reset();
    }
    m_editor = event.snapshot;
    refresh();
}

void LocalMaskController::handlePreview(const c::PreviewPresentationEvent& event)
{
    if (m_seenPreviewEvent && event.sequence.value <= m_previewSequence)
        return;
    m_seenPreviewEvent = true;
    m_previewSequence = event.sequence.value;
    if (m_entered && m_pendingTool && event.initial && !event.snapshot.editableSource.enabled)
        return;
    m_preview = event.snapshot;
    if (m_entered && !m_preview.editableSource.enabled && !event.initial)
    {
        m_entered = false;
        if (event.editableSource && event.editableSource->terminal && event.editableSource->terminal->error)
            fail(*event.editableSource->terminal->error);
    }
    const auto priorDetailRequest = m_detailRequest;
    refresh();
    if (event.detail && !m_preview.detail.enabled && priorDetailRequest && m_detailRequest == priorDetailRequest)
        clearDetail();
    if (m_preview.detail.frame && matchesDetail(*m_preview.detail.frame))
        emit detailFrameAvailable(*m_preview.detail.frame);
}

std::optional<c::PreviewExactDetailParent> LocalMaskController::currentParent() const
{
    const auto& frame = m_preview.editableSource.frame;
    if (!m_entered || !m_editor.hasSelection || !m_editor.sourceProcessingAllowed ||
        !m_preview.editableSource.enabled || !frame || !frame->frameProjection || !m_editor.maskProjection ||
        !m_preview.contentRevision || m_preview.selectedPhotoId != std::optional{m_editor.photoId})
        return {};
    const auto& context = frame->capturedContext;
    const auto& projection = *frame->frameProjection;
    const auto draft = m_editor.localMaskDraft && !m_editor.localMaskDraft->invalidated
                           ? std::optional{c::PreviewDraftIdentity{m_editor.localMaskDraft->sessionId,
                                                                   m_editor.localMaskDraft->draftRevision}}
                           : std::nullopt;
    if (context.role != c::PreviewFrameRole::EditableTool || context.photoId != m_editor.photoId ||
        context.sourceBindingToken != m_preview.sourceBindingToken ||
        context.contentRevision != m_editor.contentRevision || *m_preview.contentRevision != m_editor.contentRevision ||
        context.draftIdentity != draft || m_preview.draftIdentity != draft ||
        projection.projectionId != m_editor.maskProjection->projectionId ||
        projection.canonicalFullGeometry != m_editor.maskProjection->canonicalFullGeometry ||
        !isDisplayableProjection(projection) ||
        projection.canonicalRegion !=
            core::types::PixelRect{
                0, 0, projection.canonicalFullGeometry.width, projection.canonicalFullGeometry.height})
        return {};
    const c::PreviewExactDetailParent parent{context, projection};
    if (m_retainedPresentation && context == m_retainedPresentation->descriptor.context &&
        !hasRetainedToolPresentation())
        return {};
    return c::isValidPreviewExactDetailParent(parent) ? std::optional{parent} : std::nullopt;
}

void LocalMaskController::refresh()
{
    if (m_refreshing)
        return;
    const QScopedValueRollback<bool> refreshing(m_refreshing, true);
    if (m_ownSession && (!m_editor.localMaskDraft || m_editor.localMaskDraft->sessionId != *m_ownSession))
        m_ownSession.reset();
    const auto parent = currentParent();
    const bool changed = parent != m_parent;
    m_parent = parent;
    if (!m_entered)
        releaseView();
    else if (m_ownsView && !parent)
    {
        m_view->suspendSourcePixelReference();
        if (!hasRetainedToolPresentation())
        {
            m_retainedPresentation.reset();
            m_view->suspendPreview();
        }
    }
    if (m_editor.maskProjection && m_overlayProjection &&
        m_overlayProjection->projectionId != m_editor.maskProjection->projectionId)
        m_overlayProjection.reset();
    if (parent)
        m_overlayProjection = parent->projection;
    if (!m_entered || (!m_editor.maskProjection && !ownsDraft()))
        m_overlayProjection.reset();
    std::optional<core::types::LocalExposureMask> selected;
    if (m_selected && m_editor.maskProjection)
        for (const auto& mask : m_editor.maskProjection->projectedMasks)
            if (mask.id == *m_selected)
                selected = mask;
    if (ownsDraft(true))
    {
        selected = m_editor.localMaskDraft->projectedMask;
        m_selected = selected->id;
    }
    if (m_selected && !selected && !m_editor.localMaskDraft &&
        std::none_of(m_editor.sourceFixedLocalMasks.masks.begin(),
                     m_editor.sourceFixedLocalMasks.masks.end(),
                     [this](const auto& mask) { return mask.id == *m_selected; }))
        m_selected.reset();
    m_panel->present(m_editor, m_selected, readiness(), m_error);
    m_overlay->present(m_overlayProjection, selected, m_entered && ownsDraft());
    if (m_notifiedEntered != m_entered)
    {
        m_notifiedEntered = m_entered;
        emit toolOwnershipChanged(m_entered, m_preview.sourceBindingToken);
    }
    emit readinessChanged();
    if (changed && parent && m_preview.editableSource.frame)
    {
        m_pendingTool.reset();
        emit toolFrameAvailable(*m_preview.editableSource.frame);
    }
}

void LocalMaskController::setToolEnabled(bool enabled)
{
    if (m_editor.anyEditActive || m_editor.localMaskDraft)
        return;
    if (!enabled)
    {
        if (!m_entered || !m_editable)
            return;
        const auto result = m_editable->setPreviewEditableSource({false});
        if (result.hasError())
        {
            fail(result.error());
            return;
        }
        m_entered = false;
        m_pendingTool.reset();
        clearDetail();
        refresh();
        return;
    }
    if (!readiness().entryAllowed)
        return;
    if (m_viewport)
    {
        const auto viewport = m_viewport->setPreviewViewport(
            {{static_cast<std::uint32_t>(m_view->width()), static_cast<std::uint32_t>(m_view->height())}});
        if (viewport.hasError())
        {
            fail(viewport.error());
            return;
        }
    }
    const auto result = m_editable->setPreviewEditableSource({true});
    if (result.hasError())
    {
        fail(result.error());
        return;
    }
    m_entered = result.value().enabled;
    m_ownsView = m_entered;
    m_pendingTool = result.value().activeCapturedContext;
    m_error.clear();
    refresh();
}

void LocalMaskController::begin(std::optional<c::NewLocalMaskKind> kind)
{
    if (!readiness().mutationReady || m_editor.anyEditActive || m_editor.localMaskDraft || (!kind && !m_selected))
        return;
    const auto result = m_recipe->beginLocalMaskEdit({{m_editor.photoId, m_editor.contentRevision},
                                                      m_parent->projection.projectionId,
                                                      kind ? std::nullopt : m_selected,
                                                      kind.value_or(c::NewLocalMaskKind::LinearGradient)});
    if (result.hasValue() && result.value().localMaskDraft)
        m_ownSession = result.value().localMaskDraft->sessionId;
    (void)accept(result);
}

bool LocalMaskController::update(std::optional<core::types::LocalMaskGeometry> geometry, std::optional<float> exposure)
{
    if (!ownsDraft() || (exposure && !std::isfinite(*exposure)))
        return false;
    const auto draft = *m_editor.localMaskDraft;
    return accept(
        m_recipe->updateLocalMaskDraft({draft.sessionId, draft.draftRevision, draft.projectionId, geometry, exposure}));
}

void LocalMaskController::apply()
{
    if (!ownsDraft())
        return;
    const auto exposure = m_panel->exposureValue();
    if (!exposure)
    {
        fail({c::ClientErrorCode::InvalidArgument, {}});
        return;
    }
    if (*exposure != m_editor.localMaskDraft->projectedMask.exposureEv && !update({}, exposure))
        return;
    if (!ownsDraft())
        return;
    const auto draft = *m_editor.localMaskDraft;
    (void)accept(m_recipe->commitLocalMaskEdit(
        {draft.sessionId, draft.baseContentRevision, draft.draftRevision, draft.projectionId}));
}

void LocalMaskController::cancel()
{
    if (ownsDraft(true))
        (void)accept(m_recipe->cancelLocalMaskEdit(*m_ownSession));
}

void LocalMaskController::discrete(Action action, int offset, bool enabled)
{
    const bool history = action == Action::Undo || action == Action::Redo;
    if (m_editor.anyEditActive || m_editor.localMaskDraft ||
        !(history ? (m_entered && readiness().entryAllowed) : readiness().mutationReady))
        return;
    const c::EditorRecipeCommandTarget target{m_editor.photoId, m_editor.contentRevision};
    if (action == Action::Undo)
    {
        (void)accept(m_recipe->undoEditor(target));
        return;
    }
    if (action == Action::Redo)
    {
        (void)accept(m_recipe->redoEditor(target));
        return;
    }
    if (!m_selected)
        return;
    if (action == Action::Enabled)
    {
        (void)accept(m_recipe->setLocalMaskEnabled({target, *m_selected, enabled}));
        return;
    }
    if (action == Action::Delete)
    {
        (void)accept(m_recipe->removeLocalMask({target, *m_selected}));
        return;
    }
    std::vector<core::types::LocalMaskId> order;
    for (const auto& mask : m_editor.sourceFixedLocalMasks.masks)
        order.push_back(mask.id);
    const auto found = std::find(order.begin(), order.end(), *m_selected);
    if (found == order.end())
        return;
    const auto from = found - order.begin(), to = from + offset;
    if (to < 0 || to >= static_cast<std::ptrdiff_t>(order.size()))
        return;
    std::swap(order[static_cast<std::size_t>(from)], order[static_cast<std::size_t>(to)]);
    (void)accept(m_recipe->reorderLocalMasks({target, order}));
}

bool LocalMaskController::accept(const c::EditorResult& result)
{
    if (result.hasError())
    {
        fail(result.error());
        return false;
    }
    m_editor = result.value();
    m_error.clear();
    refresh();
    return true;
}

void LocalMaskController::fail(const c::ClientError& error)
{
    switch (error.code)
    {
    case c::ClientErrorCode::Conflict:
        m_error = tr("The editor changed. Apply or cancel the current draft, then try again.");
        break;
    case c::ClientErrorCode::InvalidArgument:
        m_error = tr("Check the mask values and try again.");
        break;
    case c::ClientErrorCode::UnsupportedFormat:
        m_error = tr("Local masks are unavailable for this source.");
        break;
    case c::ClientErrorCode::NotFound:
        m_error = tr("The selected mask is no longer available.");
        break;
    case c::ClientErrorCode::Cancelled:
        m_error = tr("Local mask preparation was cancelled.");
        break;
    default:
        m_error = tr("Local mask operation failed. Your current draft is preserved.");
        break;
    }
    refresh();
}

bool LocalMaskController::presentToolPixels(const c::PreviewCapturedContext& context,
                                            const c::PreviewFrameProjection& projection,
                                            const QImage& image)
{
    const auto& frame = m_preview.editableSource.frame;
    if (!m_parent || m_parent->context != context || m_parent->projection != projection || !frame || image.isNull() ||
        image.width() != static_cast<int>(frame->frame.width()) ||
        image.height() != static_cast<int>(frame->frame.height()))
        return false;
    m_retainedPresentation = RetainedToolPresentation{*m_parent,
                                                      m_editor.source,
                                                      m_editor.maskProjection->sourceBasis,
                                                      m_editor.maskProjection->userRotation,
                                                      image.size()};
    m_view->showPreview(image, projection);
    m_view->setSourcePixelReference(
        context.requestId, {projection.canonicalRegion.width, projection.canonicalRegion.height}, m_parent);
    return true;
}

bool LocalMaskController::hasRetainedToolPresentation() const
{
    const auto editor = m_editorClient->editorSnapshot();
    if (!m_entered || !m_ownsView || !m_retainedPresentation || !editor.hasSelection ||
        !editor.sourceProcessingAllowed || !editor.maskProjection || !m_preview.editableSource.enabled ||
        m_preview.selectedPhotoId != std::optional{editor.photoId})
        return false;
    const auto& retained = *m_retainedPresentation;
    const auto& context = retained.descriptor.context;
    const auto& projection = retained.descriptor.projection;
    const auto& basis = *editor.maskProjection;
    if (editor.localMaskDraft &&
        (!m_ownSession || editor.localMaskDraft->sessionId != *m_ownSession || editor.localMaskDraft->invalidated ||
         editor.localMaskDraft->projectionId != basis.projectionId ||
         editor.localMaskDraft->baseContentRevision != editor.contentRevision))
        return false;
    return (!editor.anyEditActive || editor.localMaskDraft.has_value()) && retained.source == editor.source &&
           context.photoId == editor.photoId && context.sourceBindingToken == m_preview.sourceBindingToken &&
           context.contentRevision.develop == editor.contentRevision.develop &&
           projection.projectionId == basis.projectionId &&
           projection.canonicalFullGeometry == basis.canonicalFullGeometry &&
           retained.sourceBasis == basis.sourceBasis && retained.rotation == basis.userRotation &&
           projection.canonicalRegion ==
               core::types::PixelRect{0, 0, basis.canonicalFullGeometry.width, basis.canonicalFullGeometry.height};
}

bool LocalMaskController::presentRetainedToolPixels(const c::PreviewCapturedContext& context,
                                                    const c::PreviewFrameProjection& projection,
                                                    const QImage& image)
{
    if (m_parent || !hasRetainedToolPresentation() || m_retainedPresentation->descriptor.context != context ||
        m_retainedPresentation->descriptor.projection != projection || image.isNull() ||
        image.size() != m_retainedPresentation->rasterSize)
        return false;
    m_view->showPreview(image, projection);
    return true;
}

void LocalMaskController::requestDetail(c::PreviewRequestId source, c::PreviewSourceRegion region)
{
    if (!m_detail || !m_parent || m_parent->context.requestId != source)
        return;
    const c::SetPreviewDetailCommand command{true, source, region, m_parent};
    const auto result = m_detail->setPreviewDetail(command);
    if (result.hasError())
    {
        fail(result.error());
        return;
    }
    m_detailCommand = command;
    m_detailRequest = result.value().activeRequestId;
}

void LocalMaskController::clearDetail()
{
    const bool active = m_detailCommand.has_value();
    m_detailCommand.reset();
    m_detailRequest.reset();
    if (active && m_detail)
        (void)m_detail->setPreviewDetail({false});
    if (active || m_ownsView)
        m_view->clearSourceDetailPreview();
}

void LocalMaskController::releaseView()
{
    m_retainedPresentation.reset();
    if (!m_ownsView)
        return;
    clearDetail();
    m_view->suspendSourcePixelReference();
    m_view->suspendPreview();
    m_ownsView = false;
}

bool LocalMaskController::matchesDetail(const c::PreviewDetailFrameSnapshot& frame) const
{
    if (!m_preview.detail.enabled || !m_preview.detail.frame || !m_parent || !m_detailCommand || !m_detailRequest ||
        frame.requestId != *m_detailRequest || m_preview.detail.frame->requestId != frame.requestId ||
        m_preview.detail.frame->capturedContext != frame.capturedContext ||
        m_preview.detail.frame->frameProjection != frame.frameProjection ||
        m_preview.detail.frame->region != frame.region || m_preview.detail.frame->exactParent != frame.exactParent ||
        !frame.capturedContext || !frame.frameProjection || frame.exactParent != m_parent ||
        frame.sourceFrameRequestId != m_parent->context.requestId || frame.region != m_detailCommand->region ||
        !c::isValidPreviewFrameProjection(*frame.frameProjection))
        return false;
    const auto& context = *frame.capturedContext;
    const auto& parent = m_parent->context;
    const auto& p = m_parent->projection;
    const auto& r = frame.region;
    if (context.role != c::PreviewFrameRole::Detail || context.requestId != frame.requestId ||
        context.requestId == parent.requestId || context.photoId != parent.photoId ||
        frame.photoId != context.photoId || context.sourceBindingToken != parent.sourceBindingToken ||
        context.contentRevision != parent.contentRevision || context.draftIdentity != parent.draftIdentity ||
        context.previewSequence != parent.previewSequence || frame.capturedPreviewSequence != context.previewSequence ||
        frame.capturedDevelopRevision != context.contentRevision.develop || r.x >= p.canonicalRegion.width ||
        r.y >= p.canonicalRegion.height || r.width == 0 || r.height == 0 || r.width > p.canonicalRegion.width - r.x ||
        r.height > p.canonicalRegion.height - r.y)
        return false;
    return frame.frameProjection->projectionId == p.projectionId &&
           frame.frameProjection->canonicalFullGeometry == p.canonicalFullGeometry &&
           frame.frameProjection->canonicalRegion ==
               core::types::PixelRect{p.canonicalRegion.x + r.x, p.canonicalRegion.y + r.y, r.width, r.height} &&
           frame.frame.width() == r.width && frame.frame.height() == r.height;
}

bool LocalMaskController::presentDetailPixels(const c::PreviewDetailFrameSnapshot& frame, const QImage& image)
{
    if (!matchesDetail(frame) || image.isNull() || image.width() != static_cast<int>(frame.region.width) ||
        image.height() != static_cast<int>(frame.region.height) ||
        !m_view->acceptsSourceDetail(
            frame.sourceFrameRequestId, frame.region, frame.exactParent, frame.frameProjection))
        return false;
    m_view->setSourceDetailPreview(image, frame.region, frame.frameProjection);
    return true;
}

}  // namespace flexraw::ui::editor
