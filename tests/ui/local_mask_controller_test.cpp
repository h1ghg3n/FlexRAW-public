#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <memory>
#include <utility>
#include <vector>

#include <QApplication>
#include <QCheckBox>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMouseEvent>
#include <QPushButton>
#include <QSlider>
#include <QStyleOptionSlider>
#include <QTimer>

#include <gtest/gtest.h>

#include "display_frame_qt_adapter.h"
#include "local_mask_controller.h"
#include "local_mask_overlay.h"
#include "local_mask_panel.h"
#include "preview_widget.h"

namespace flexraw::ui::editor
{
namespace
{
namespace c = core::client;

class MaskSubscription final : public c::IEditorStateSubscription, public c::IPreviewPresentationSubscription
{
public:
    // 목적: test callback 전달을 차단
    // 입력: 없음
    // 출력: active=false
    void unsubscribe() noexcept override
    {
        active = false;
    }
    // 목적: subscription 상태 조회
    // 입력: 없음
    // 출력: callback 전달 가능 여부
    bool isActive() const noexcept override
    {
        return active;
    }
    bool active{true};
};

class MaskOwner final : public c::IEditorClient,
                        public c::IEditorRecipeClient,
                        public c::IEditorStateEventSource,
                        public c::IPreviewPresentationEventSource,
                        public c::IPreviewEditableSourceClient,
                        public c::IPreviewDetailClient,
                        public c::IPreviewPresentationClient
{
public:
    // 목적: fake authority의 초기 상태 조립
    // 입력: 없음
    // 출력: 아직 canonical parent가 없는 선택된 Raster
    MaskOwner()
    {
        state.hasSelection = true;
        state.photoId = {7};
        state.source = c::EditorSourceSnapshot{"C:/fixture.png", "png", "fixture.png", c::CatalogFileKind::RasterImage};
        state.sourceProcessingAllowed = true;
        state.developRevision = {10};
        state.contentRevision = {{10}, {0}};
        preview.selectedPhotoId = state.photoId;
        preview.sourceBindingToken = {8};
        preview.contentRevision = state.contentRevision;
    }
    // 목적: fake immutable snapshot 조회
    // 입력: 없음
    // 출력: fake owner의 현재 값
    c::EditorSnapshot editorSnapshot() const override
    {
        return state;
    }
    // 목적: 이 fixture의 legacy 호출 오류 기록
    // 입력: 없음
    // 출력: 명시적 unsupported 오류
    c::EditorResult unsupported()
    {
        ++legacyCalls;
        return c::EditorResult::failure({c::ClientErrorCode::UnsupportedFormat, "private legacy diagnostic"});
    }
    // 목적: fixture가 사용하지 않는 source activation 차단
    // 입력: command: 미사용
    // 출력: unsupported
    c::EditorResult activateSource(const c::ActivateEditorSourceCommand&) override
    {
        return unsupported();
    }
    // 목적: fixture가 사용하지 않는 selection command 차단
    // 입력: command: 미사용
    // 출력: unsupported
    c::EditorResult selectPhoto(const c::SelectEditorPhotoCommand&) override
    {
        return unsupported();
    }
    // 목적: fixture가 사용하지 않는 selection clear 차단
    // 입력: 없음
    // 출력: unsupported
    c::EditorResult clearEditorSelection() override
    {
        return unsupported();
    }
    // 목적: legacy global mutation 차단
    // 입력: command: 미사용
    // 출력: unsupported
    c::EditorResult updateDevelopParams(const c::UpdateDevelopParamsCommand&) override
    {
        return unsupported();
    }
    // 목적: legacy gesture begin 차단
    // 입력: 없음
    // 출력: unsupported
    c::EditorResult beginAdjustment() override
    {
        return unsupported();
    }
    // 목적: legacy gesture end 차단
    // 입력: 없음
    // 출력: unsupported
    c::EditorResult endAdjustment() override
    {
        return unsupported();
    }
    // 목적: legacy undo 사용 검출
    // 입력: 없음
    // 출력: unsupported
    c::EditorResult undoDevelop() override
    {
        return unsupported();
    }
    // 목적: legacy redo 사용 검출
    // 입력: 없음
    // 출력: unsupported
    c::EditorResult redoDevelop() override
    {
        return unsupported();
    }
    // 목적: implicit Save 사용 검출
    // 입력: 없음
    // 출력: unsupported
    c::EditorResult saveDevelopState() override
    {
        return unsupported();
    }
    // 목적: fake Editor subscriber 연결
    // 입력: callback: consumer
    // 출력: explicit lifetime handle
    c::EditorStateSubscriptionResult subscribeToEditorState(c::EditorStateCallback callback) override
    {
        editorCallback = std::move(callback);
        editorSub = std::make_shared<MaskSubscription>();
        return c::EditorStateSubscriptionResult::success(editorSub);
    }
    // 목적: fake Preview subscriber 연결
    // 입력: callback: consumer
    // 출력: explicit lifetime handle
    c::PreviewPresentationSubscriptionResult subscribeToPreviewPresentation(
        c::PreviewPresentationCallback callback) override
    {
        previewCallback = std::move(callback);
        previewSub = std::make_shared<MaskSubscription>();
        return c::PreviewPresentationSubscriptionResult::success(previewSub);
    }
    // 목적: 현재 fake Editor 상태 전달
    // 입력: 없음
    // 출력: public event callback
    void editorEvent()
    {
        if (editorSub && editorSub->active)
            editorCallback({{++editorSequence}, false, state});
    }
    // 목적: 현재 fake Preview 상태 전달
    // 입력: 없음
    // 출력: public event callback
    void previewEvent()
    {
        if (previewSub && previewSub->active)
            previewCallback({{++previewSequence}, false, preview});
    }
    // 목적: 현재 fake identity에 속한 Tool context 생성
    // 입력: id: fake request ID
    // 출력: immutable captured payload
    c::PreviewCapturedContext context(std::uint64_t id) const
    {
        return {{id},
                state.photoId,
                preview.sourceBindingToken,
                state.contentRevision,
                state.localMaskDraft ? std::optional{c::PreviewDraftIdentity{state.localMaskDraft->sessionId,
                                                                             state.localMaskDraft->draftRevision}}
                                     : std::nullopt,
                c::PreviewFrameRole::EditableTool,
                {90}};
    }
    // 목적: fake pixels를 owned neutral frame으로 생성
    // 입력: width/height: native 또는 proxy 크기
    // 출력: deterministic blue raster
    c::DisplayFrame pixels(std::uint32_t width, std::uint32_t height) const
    {
        std::vector<std::uint8_t> bytes(static_cast<std::size_t>(width) * height * 4, 255);
        for (std::size_t i = 0; i < bytes.size(); i += 4)
        {
            bytes[i + 1] = 0;
            bytes[i + 2] = 0;
        }
        return *c::DisplayFrame::create(width, height, static_cast<std::size_t>(width) * 4, 1, std::move(bytes));
    }
    // 목적: baseline 또는 own-draft의 verified Tool Final 전달
    // 입력: 없음
    // 출력: Editor projection 및 public accepted frame
    void finalTool()
    {
        c::EditorMaskProjection projection;
        projection.projectionId = 47;
        projection.canonicalFullGeometry = {800, 600};
        projection.committedCropRegion = {0, 0, 800, 600};
        projection.latestAcceptedFrameRegion = projection.committedCropRegion;
        projection.latestAcceptedFrameRequestId = {++requestSequence};
        projection.sourceBasis.sha256.emplace();
        projection.sourceBasis.width = 800;
        projection.sourceBasis.height = 600;
        projection.projectedMasks = state.sourceFixedLocalMasks.masks;
        state.maskProjection = projection;
        state.localMaskMutationAvailable = true;
        const auto captured = context(requestSequence);
        preview.contentRevision = state.contentRevision;
        preview.draftIdentity = captured.draftIdentity;
        preview.editableSource.enabled = true;
        preview.editableSource.activeRequestId.reset();
        preview.editableSource.activeCapturedContext.reset();
        preview.editableSource.frame = c::PreviewEditableSourceFrameSnapshot{
            captured, pixels(101, 77), c::PreviewFrameProjection{47, {800, 600}, {0, 0, 800, 600}}};
        editorEvent();
        previewEvent();
    }
    // 목적: own-draft pixel pending 발행
    // 입력: 없음
    // 출력: active context만 있고 accepted pixels는 없는 event
    void pending()
    {
        const auto captured = context(++requestSequence);
        preview.contentRevision = state.contentRevision;
        preview.draftIdentity = captured.draftIdentity;
        preview.editableSource.frame.reset();
        preview.editableSource.activeRequestId = captured.requestId;
        preview.editableSource.activeCapturedContext = captured;
        previewEvent();
    }
    // 목적: independent enable command 기록
    // 입력: command: 사용자 선택
    // 출력: processing opt-in 전에도 준비를 시작하는 pending context
    c::PreviewEditableSourceResult setPreviewEditableSource(const c::SetPreviewEditableSourceCommand& command) override
    {
        enables.push_back(command.enabled);
        if (prepareError)
        {
            const auto error = *prepareError;
            prepareError.reset();
            return c::PreviewEditableSourceResult::failure(error);
        }
        preview.editableSource.enabled = command.enabled;
        const auto captured = context(++requestSequence);
        return c::PreviewEditableSourceResult::success(
            {command.enabled,
             command.enabled ? std::optional{captured.requestId} : std::nullopt,
             command.enabled ? std::optional{captured} : std::nullopt});
    }
    // 목적: bounded detail command 기록
    // 입력: command: public exact request
    // 출력: fake accepted request
    c::PreviewDetailResult setPreviewDetail(const c::SetPreviewDetailCommand& command) override
    {
        details.push_back(command);
        detailId = {++requestSequence};
        preview.detail.enabled = command.enabled;
        preview.detail.activeRequestId = command.enabled ? std::optional{detailId} : std::nullopt;
        if (!command.enabled)
            preview.detail.frame.reset();
        return c::PreviewDetailResult::success({command.enabled,
                                                command.enabled ? std::optional{detailId} : std::nullopt,
                                                command.sourceFrameRequestId,
                                                command.region,
                                                command.exactParent,
                                                {}});
    }
    // 목적: public viewport command 기록
    // 입력: command: widget target
    // 출력: accepted viewport
    c::PreviewViewportResult setPreviewViewport(const c::SetPreviewViewportCommand& command) override
    {
        viewports.push_back(command.viewport);
        return c::PreviewViewportResult::success(command.viewport);
    }
    // 목적: fixture 외부 cancel 경로 차단
    // 입력: id: 미사용
    // 출력: typed error
    c::PreviewRequestCancelResult cancelPreviewRequest(c::PreviewRequestId) override
    {
        return c::PreviewRequestCancelResult::failure({c::ClientErrorCode::Conflict, {}});
    }
    // 목적: 실패 주입 또는 current snapshot 반환
    // 입력: 없음
    // 출력: authoritative fake result
    c::EditorResult reply()
    {
        if (nextError)
        {
            const auto error = *nextError;
            nextError.reset();
            return c::EditorResult::failure(error);
        }
        return c::EditorResult::success(state);
    }
    // 목적: fake Runtime-issued draft 생성
    // 입력: command: 검증할 target/kind
    // 출력: draft revision3인 snapshot
    c::EditorResult beginLocalMaskEdit(const c::BeginLocalMaskEditCommand& command) override
    {
        begins.push_back(command);
        EXPECT_EQ(state.contentRevision, command.target.expectedContentRevision);
        EXPECT_EQ(47U, command.projectionId);
        if (nextError)
            return reply();
        core::types::LocalExposureMask mask;
        const bool creating = !command.maskId;
        if (creating)
        {
            mask.id.bytes.back() = ++maskSequence;
            if (command.kind == c::NewLocalMaskKind::RadialGradient)
                mask.geometry = core::types::RadialGradientMask{};
        }
        else
            mask = *std::find_if(state.sourceFixedLocalMasks.masks.begin(),
                                 state.sourceFixedLocalMasks.masks.end(),
                                 [&](const auto& value) { return value.id == *command.maskId; });
        state.localMaskDraft =
            c::LocalMaskDraftSnapshot{++sessionSequence, 3, state.contentRevision, 47, mask, creating, false};
        state.anyEditActive = true;
        return reply();
    }
    // 목적: fake Runtime의 비연속 revision 갱신
    // 입력: command: expected draft와 feature patch
    // 출력: revision+7의 snapshot
    c::EditorResult updateLocalMaskDraft(const c::UpdateLocalMaskDraftCommand& command) override
    {
        updates.push_back(command);
        if (nextError)
            return reply();
        EXPECT_EQ(state.localMaskDraft->draftRevision, command.expectedDraftRevision);
        EXPECT_EQ(state.localMaskDraft->sessionId, command.sessionId);
        if (command.geometry)
            state.localMaskDraft->projectedMask.geometry = *command.geometry;
        if (command.exposureEv)
            state.localMaskDraft->projectedMask.exposureEv = *command.exposureEv;
        state.localMaskDraft->draftRevision += 7;
        return reply();
    }
    // 목적: fake commit을 한 discrete state로 반영
    // 입력: command: 마지막 returned revision
    // 출력: committed snapshot
    c::EditorResult commitLocalMaskEdit(const c::CommitLocalMaskEditCommand& command) override
    {
        commits.push_back(command);
        if (nextError)
            return reply();
        EXPECT_EQ(state.localMaskDraft->draftRevision, command.expectedDraftRevision);
        undoStates.push_back(state);
        const auto mask = state.localMaskDraft->projectedMask;
        if (state.localMaskDraft->creating)
            state.sourceFixedLocalMasks.masks.push_back(mask);
        else
            for (auto& current : state.sourceFixedLocalMasks.masks)
                if (current.id == mask.id)
                    current = mask;
        state.localMaskDraft.reset();
        state.anyEditActive = false;
        changed();
        return reply();
    }
    // 목적: fake active draft 취소
    // 입력: session: Runtime token
    // 출력: history 불변 snapshot
    c::EditorResult cancelLocalMaskEdit(std::uint64_t session) override
    {
        cancels.push_back(session);
        if (nextError)
            return reply();
        state.localMaskDraft.reset();
        state.anyEditActive = false;
        return reply();
    }
    // 목적: discrete update 뒤 fake authoritative revision 변경
    // 입력: 없음
    // 출력: dirty/history 상태
    void changed()
    {
        ++state.contentRevision.localMasks.value;
        state.dirty = true;
        state.canUndo = true;
        if (state.maskProjection)
            state.maskProjection->projectedMasks = state.sourceFixedLocalMasks.masks;
    }
    // 목적: enabled command 기록
    // 입력: command: ID와 target
    // 출력: fake updated snapshot
    c::EditorResult setLocalMaskEnabled(const c::SetLocalMaskEnabledCommand& command) override
    {
        toggles.push_back(command);
        if (nextError)
            return reply();
        undoStates.push_back(state);
        for (auto& mask : state.sourceFixedLocalMasks.masks)
            if (mask.id == command.maskId)
                mask.enabled = command.enabled;
        changed();
        return reply();
    }
    // 목적: delete-last의 explicit empty 응답 생성
    // 입력: command: ID와 target
    // 출력: fake updated snapshot
    c::EditorResult removeLocalMask(const c::RemoveLocalMaskCommand& command) override
    {
        deletes.push_back(command);
        if (nextError)
            return reply();
        undoStates.push_back(state);
        std::erase_if(state.sourceFixedLocalMasks.masks, [&](const auto& mask) { return mask.id == command.maskId; });
        if (state.sourceFixedLocalMasks.masks.empty())
            state.sourceFixedLocalMasks = {};
        changed();
        return reply();
    }
    // 목적: 전체 stable-ID permutation 기록
    // 입력: command: 전체 ID 순서
    // 출력: fake updated snapshot
    c::EditorResult reorderLocalMasks(const c::ReorderLocalMasksCommand& command) override
    {
        reorders.push_back(command);
        if (nextError)
            return reply();
        undoStates.push_back(state);
        const auto old = state.sourceFixedLocalMasks.masks;
        state.sourceFixedLocalMasks.masks.clear();
        for (const auto& id : command.order)
            state.sourceFixedLocalMasks.masks.push_back(
                *std::find_if(old.begin(), old.end(), [&](const auto& mask) { return mask.id == id; }));
        changed();
        return reply();
    }
    // 목적: aggregate undo 응답 생성
    // 입력: target: expected photo/content
    // 출력: fake authority의 global/local 모두 변경
    c::EditorResult undoEditor(const c::EditorRecipeCommandTarget& target) override
    {
        undos.push_back(target);
        if (nextError)
            return reply();
        redoStates.push_back(state);
        const auto previous = undoStates.back();
        undoStates.pop_back();
        state.params = previous.params;
        state.sourceFixedLocalMasks = previous.sourceFixedLocalMasks;
        changed();
        state.canUndo = !undoStates.empty();
        state.canRedo = true;
        return reply();
    }
    // 목적: aggregate redo 응답 생성
    // 입력: target: expected photo/content
    // 출력: fake authority의 global/local 모두 변경
    c::EditorResult redoEditor(const c::EditorRecipeCommandTarget& target) override
    {
        redos.push_back(target);
        if (nextError)
            return reply();
        undoStates.push_back(state);
        const auto next = redoStates.back();
        redoStates.pop_back();
        state.params = next.params;
        state.sourceFixedLocalMasks = next.sourceFixedLocalMasks;
        changed();
        state.canRedo = !redoStates.empty();
        return reply();
    }

    c::EditorSnapshot state;
    c::PreviewPresentationSnapshot preview;
    c::EditorStateCallback editorCallback;
    c::PreviewPresentationCallback previewCallback;
    std::shared_ptr<MaskSubscription> editorSub, previewSub;
    std::optional<c::ClientError> nextError;
    std::optional<c::ClientError> prepareError;
    std::vector<bool> enables;
    std::vector<c::PreviewViewport> viewports;
    std::vector<c::SetPreviewDetailCommand> details;
    std::vector<c::BeginLocalMaskEditCommand> begins;
    std::vector<c::UpdateLocalMaskDraftCommand> updates;
    std::vector<c::CommitLocalMaskEditCommand> commits;
    std::vector<std::uint64_t> cancels;
    std::vector<c::SetLocalMaskEnabledCommand> toggles;
    std::vector<c::RemoveLocalMaskCommand> deletes;
    std::vector<c::ReorderLocalMasksCommand> reorders;
    std::vector<c::EditorRecipeCommandTarget> undos, redos;
    std::vector<c::EditorSnapshot> undoStates, redoStates;
    c::PreviewRequestId detailId;
    std::uint64_t requestSequence{100}, sessionSequence{500}, editorSequence{0}, previewSequence{0};
    std::uint8_t maskSequence{0};
    int legacyCalls{0};
};

struct NormalNativePresentation
{
    c::PreviewExactDetailParent parent;
    c::PreviewSourceRegion region;
    c::PreviewFrameProjection child;
    QRectF target;
    qreal scale{0};
};

// 목적: 실제 PreviewWidget에 Normal parent와 native painted pixels 설치
// 입력: view: public camera/widget
// 출력: 보존 여부를 검사할 descriptor와 camera
NormalNativePresentation installNormalNative(PreviewWidget& view)
{
    const c::PreviewFrameProjection projection{71, {800, 600}, {0, 0, 800, 600}};
    const c::PreviewCapturedContext context{{700}, {7}, {8}, {{10}, {0}}, {}, c::PreviewFrameRole::Normal, {90}};
    const c::PreviewExactDetailParent parent{context, projection};
    QImage image(101, 77, QImage::Format_RGB32);
    image.fill(Qt::red);
    view.showPreview(image, projection);
    view.setSourcePixelReference(context.requestId, {800, 600}, parent);
    std::optional<c::PreviewSourceRegion> requested;
    const auto connection = QObject::connect(
        &view, &PreviewWidget::sourceDetailRequested, &view, [&](auto, const auto& region) { requested = region; });
    view.showSourcePixelsAt100Percent();
    QObject::disconnect(connection);
    EXPECT_TRUE(requested);
    if (!requested)
        return {};
    const c::PreviewFrameProjection child{
        71, {800, 600}, {requested->x, requested->y, requested->width, requested->height}};
    QImage detail(static_cast<int>(requested->width), static_cast<int>(requested->height), QImage::Format_RGB32);
    detail.fill(Qt::blue);
    view.setSourceDetailPreview(detail, *requested, child);
    return {parent, *requested, child, view.presentationImageRect(), view.presentationScale()};
}

// 목적: Normal pixels/parent/detail/camera가 controller 관찰로 바뀌지 않았는지 확인
// 입력: view/presentation: public view와 기존 descriptor
// 출력: public consumer assertions
void expectNormalNative(PreviewWidget& view, const NormalNativePresentation& presentation)
{
    EXPECT_TRUE(view.hasSourceDetailPreview());
    EXPECT_TRUE(view.acceptsSourceDetail(
        presentation.parent.context.requestId, presentation.region, presentation.parent, presentation.child));
    EXPECT_TRUE(view.isSourcePixelProjectionActive());
    EXPECT_DOUBLE_EQ(presentation.scale, view.presentationScale());
    EXPECT_EQ(presentation.target, view.presentationImageRect());
    const auto image = view.grab().toImage();
    EXPECT_EQ(QColor(Qt::blue), image.pixelColor(image.width() / 2, image.height() / 2));
}

TEST(LocalMaskIsolationTest, UnopenedAndMissingCapabilityPreserveNormalParentDetailCameraAndPixels)
{
    for (const bool capability : {false, true})
    {
        MaskOwner owner;
        PreviewWidget view;
        view.resize(500, 400);
        view.show();
        QApplication::processEvents();
        const auto normal = installNormalNative(view);
        LocalMaskOverlay overlay(view);
        LocalMaskPanel panel;
        auto controller = std::make_unique<LocalMaskController>(owner,
                                                                owner,
                                                                owner,
                                                                panel,
                                                                overlay,
                                                                view,
                                                                capability ? &owner : nullptr,
                                                                capability ? &owner : nullptr,
                                                                &owner,
                                                                &owner);
        expectNormalNative(view, normal);
        owner.editorEvent();
        owner.previewEvent();
        expectNormalNative(view, normal);
        controller.reset();
        expectNormalNative(view, normal);
        EXPECT_TRUE(owner.enables.empty());
        EXPECT_TRUE(owner.details.empty());
    }
}

class LocalMaskControllerTest : public testing::Test
{
public:
    // 목적: public client와 GUI view가 연결된 test leaf 생성
    // 입력: 없음
    // 출력: fake presentation owner를 포함한 fixture
    void SetUp() override
    {
        view.resize(500, 400);
        overlay = std::make_unique<LocalMaskOverlay>(view);
        controller = std::make_unique<LocalMaskController>(
            owner, owner, owner, panel, *overlay, view, &owner, &owner, &owner, &owner);
        QObject::connect(
            controller.get(), &LocalMaskController::toolFrameAvailable, controller.get(), [this](const auto& frame) {
                EXPECT_TRUE(controller->presentToolPixels(
                    frame.capturedContext, *frame.frameProjection, facade::toQImage(frame.frame)));
            });
        QObject::connect(
            controller.get(), &LocalMaskController::detailFrameAvailable, controller.get(), [this](const auto& frame) {
                EXPECT_TRUE(controller->presentDetailPixels(frame, facade::toQImage(frame.frame)));
            });
        view.show();
        QApplication::processEvents();
        owner.editorEvent();
        owner.previewEvent();
    }
    // 목적: object name으로 실제 button을 click
    // 입력: name: public UI object name suffix
    // 출력: public command 경로 실행
    void click(const char* name)
    {
        auto* button = panel.findChild<QPushButton*>(QStringLiteral("localMask") + QString::fromLatin1(name));
        ASSERT_NE(nullptr, button);
        button->click();
    }
    // 목적: accepted initial parent 생성
    // 입력: 없음
    // 출력: mutation-ready public view
    void ready()
    {
        click("Tool");
        owner.finalTool();
        ASSERT_TRUE(controller->readiness().mutationReady);
    }
    // 목적: local numeric field에 실제 editingFinished 전달
    // 입력: value: 사용자 입력
    // 출력: typed EV command
    void exposure(const char* value)
    {
        auto* field = panel.findChild<QLineEdit*>(QStringLiteral("localMaskExposure"));
        field->setText(QString::fromLatin1(value));
        ASSERT_TRUE(QMetaObject::invokeMethod(field, "editingFinished", Qt::DirectConnection));
    }
    // 목적: 실제 public overlay pointer event 전달
    // 입력: type/point/buttons: Qt pointer payload
    // 출력: GUI hit-test/drag 실행
    void pointer(QEvent::Type type, QPointF point, Qt::MouseButtons buttons)
    {
        const auto button = type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton;
        QMouseEvent event(type, point, point, view.mapToGlobal(point.toPoint()), button, buttons, Qt::NoModifier);
        QApplication::sendEvent(overlay.get(), &event);
    }
    // 목적: current camera에서 normalized point 위치 계산
    // 입력: x/y: canonical normalized 좌표
    // 출력: widget 좌표
    QPointF point(double x, double y) const
    {
        const auto target = view.presentationImageRect();
        return target.topLeft() + QPointF(x * target.width(), y * target.height());
    }

    MaskOwner owner;
    PreviewWidget view;
    LocalMaskPanel panel;
    std::unique_ptr<LocalMaskOverlay> overlay;
    std::unique_ptr<LocalMaskController> controller;
};

TEST_F(LocalMaskControllerTest, EntryPreparesEmptySourceWithoutMutationCapabilityAndRejectsAbsentInvalidProof)
{
    EXPECT_FALSE(owner.state.localMaskMutationAvailable);
    EXPECT_TRUE(controller->readiness().entryAllowed);
    click("Tool");
    owner.pending();
    EXPECT_TRUE(controller->readiness().entered);
    EXPECT_FALSE(controller->readiness().parentReady);
    click("Linear");
    EXPECT_TRUE(owner.begins.empty());
    owner.finalTool();
    ASSERT_TRUE(controller->readiness().mutationReady);
    owner.preview.editableSource.frame->frameProjection.reset();
    owner.previewEvent();
    EXPECT_FALSE(controller->readiness().parentReady);
    click("Linear");
    EXPECT_TRUE(owner.begins.empty());
    owner.finalTool();
    owner.preview.editableSource.frame->frameProjection->projectionId = 0;
    owner.previewEvent();
    EXPECT_FALSE(controller->readiness().mutationReady);
    owner.finalTool();
    EXPECT_TRUE(controller->readiness().mutationReady);
    EXPECT_FALSE(owner.preview.cropEditing.enabled);
}

TEST_F(LocalMaskControllerTest, CropAndBeforeBlockEntryWithoutImplicitTransitionCommands)
{
    owner.preview.cropEditing.enabled = true;
    owner.previewEvent();
    EXPECT_FALSE(controller->readiness().entryAllowed);
    click("Tool");
    EXPECT_TRUE(owner.enables.empty());
    owner.preview.cropEditing.enabled = false;
    owner.preview.comparison.enabled = true;
    owner.previewEvent();
    EXPECT_FALSE(controller->readiness().entryAllowed);
    click("Tool");
    EXPECT_TRUE(owner.enables.empty());
    owner.preview.comparison.enabled = false;
    owner.previewEvent();
    EXPECT_TRUE(controller->readiness().entryAllowed);
    click("Tool");
    ASSERT_EQ(1U, owner.enables.size());
    EXPECT_TRUE(owner.enables.front());
}

TEST_F(LocalMaskControllerTest, ClosedToolStopsOwningViewBeforeNormalPresentationResumes)
{
    ready();
    view.showSourcePixelsAt100Percent();
    click("Tool");
    ASSERT_EQ(std::vector<bool>({true, false}), owner.enables);
    const auto normal = installNormalNative(view);
    const auto commandCount = owner.details.size();
    owner.editorEvent();
    owner.previewEvent();
    expectNormalNative(view, normal);
    controller.reset();
    expectNormalNative(view, normal);
    EXPECT_EQ(commandCount, owner.details.size());
    EXPECT_EQ(std::vector<bool>({true, false}), owner.enables);
}

TEST_F(LocalMaskControllerTest, FailedEntryDoesNotOwnViewAndExplicitRetryCanPrepareSource)
{
    const auto normal = installNormalNative(view);
    owner.prepareError = c::ClientError{c::ClientErrorCode::DecodeFailed, "private decoder diagnostic"};
    click("Tool");
    EXPECT_FALSE(controller->readiness().entered);
    expectNormalNative(view, normal);
    EXPECT_FALSE(
        panel.findChild<QLabel*>(QStringLiteral("localMaskError"))->text().contains(QStringLiteral("private")));
    click("Tool");
    owner.finalTool();
    EXPECT_TRUE(controller->readiness().mutationReady);
    EXPECT_EQ(std::vector<bool>({true, true}), owner.enables);
}

TEST_F(LocalMaskControllerTest, SeveralExposureUpdatesUseReturnedRevisionAndCommitExactlyOnce)
{
    ready();
    click("Linear");
    ASSERT_EQ(1U, owner.begins.size());
    EXPECT_EQ(c::NewLocalMaskKind::LinearGradient, owner.begins.front().kind);
    exposure("1.5");
    exposure("-2.25");
    ASSERT_EQ(2U, owner.updates.size());
    EXPECT_EQ(3U, owner.updates[0].expectedDraftRevision);
    EXPECT_EQ(10U, owner.updates[1].expectedDraftRevision);
    EXPECT_TRUE(owner.commits.empty());
    click("Undo");
    click("Delete");
    click("Up");
    EXPECT_TRUE(owner.undos.empty());
    EXPECT_TRUE(owner.deletes.empty());
    EXPECT_TRUE(owner.reorders.empty());
    click("Apply");
    click("Apply");
    ASSERT_EQ(1U, owner.commits.size());
    EXPECT_EQ(17U, owner.commits.front().expectedDraftRevision);
    ASSERT_EQ(1U, owner.state.sourceFixedLocalMasks.masks.size());
    EXPECT_FLOAT_EQ(-2.25F, owner.state.sourceFixedLocalMasks.masks.front().exposureEv);
    EXPECT_EQ(0, owner.legacyCalls);
}

TEST_F(LocalMaskControllerTest, ApplyFlushesUnfinishedExposureExactlyOnce)
{
    ready();
    click("Linear");
    panel.findChild<QLineEdit*>(QStringLiteral("localMaskExposure"))->setText(QStringLiteral("4.25"));
    click("Apply");
    ASSERT_EQ(1U, owner.updates.size());
    ASSERT_EQ(1U, owner.commits.size());
    EXPECT_EQ(10U, owner.commits.front().expectedDraftRevision);
    EXPECT_FLOAT_EQ(4.25F, owner.state.sourceFixedLocalMasks.masks.front().exposureEv);
}

TEST_F(LocalMaskControllerTest, EnterKeepsInvalidInputAndThenPatchesLatestValidExposureBeforeOneCommit)
{
    ready();
    click("Radial");
    panel.show();
    panel.activateWindow();
    auto* field = panel.findChild<QLineEdit*>(QStringLiteral("localMaskExposure"));
    field->setFocus();
    QApplication::processEvents();
    field->setText(QStringLiteral("nan"));
    QKeyEvent invalidEnter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
    QApplication::sendEvent(field, &invalidEnter);
    EXPECT_TRUE(owner.updates.empty());
    EXPECT_TRUE(owner.commits.empty());
    EXPECT_TRUE(controller->readiness().ownDraft);
    EXPECT_EQ(QStringLiteral("nan"), field->text());
    field->setText(QStringLiteral("-1.75"));
    QKeyEvent validEnter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
    QApplication::sendEvent(field, &validEnter);
    ASSERT_EQ(1U, owner.updates.size());
    ASSERT_EQ(1U, owner.commits.size());
    EXPECT_FLOAT_EQ(-1.75F, owner.state.sourceFixedLocalMasks.masks.front().exposureEv);
}

TEST_F(LocalMaskControllerTest, RadialEscCancelsWithoutCommitAndOtherAdapterDraftIsNotOwned)
{
    ready();
    click("Radial");
    ASSERT_TRUE(owner.state.localMaskDraft);
    EXPECT_TRUE(
        std::holds_alternative<core::types::RadialGradientMask>(owner.state.localMaskDraft->projectedMask.geometry));
    const auto session = owner.state.localMaskDraft->sessionId;
    exposure("0.5");
    QKeyEvent escape(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
    QApplication::sendEvent(overlay.get(), &escape);
    ASSERT_EQ(1U, owner.cancels.size());
    EXPECT_EQ(session, owner.cancels.front());
    EXPECT_TRUE(owner.commits.empty());
    EXPECT_TRUE(owner.state.sourceFixedLocalMasks.masks.empty());
    owner.state.localMaskDraft = c::LocalMaskDraftSnapshot{999, 1, owner.state.contentRevision, 47, {}, false, false};
    owner.state.anyEditActive = true;
    owner.editorEvent();
    owner.finalTool();
    EXPECT_FALSE(controller->readiness().ownDraft);
    EXPECT_FALSE(controller->readiness().mutationReady);
    controller.reset();
    EXPECT_EQ(1U, owner.cancels.size());
    EXPECT_EQ(std::vector<bool>({true}), owner.enables);
}

TEST_F(LocalMaskControllerTest, TypedFailureAndQueuedOldEditorSnapshotDoNotLoseCurrentDraftOrExposeDiagnostics)
{
    ready();
    click("Linear");
    const auto initial = owner.state;
    owner.nextError = c::ClientError{c::ClientErrorCode::PermissionDenied, "secret filesystem diagnostic"};
    exposure("2.5");
    ASSERT_TRUE(owner.state.localMaskDraft);
    EXPECT_EQ(initial.localMaskDraft, owner.state.localMaskDraft);
    const auto text = panel.findChild<QLabel*>(QStringLiteral("localMaskError"))->text();
    EXPECT_FALSE(text.isEmpty());
    EXPECT_FALSE(text.contains(QStringLiteral("secret")));
    exposure("3.5");
    ASSERT_EQ(10U, owner.state.localMaskDraft->draftRevision);
    owner.editorCallback({{++owner.editorSequence}, true, initial});
    click("Apply");
    ASSERT_EQ(1U, owner.commits.size());
    EXPECT_EQ(10U, owner.commits.front().expectedDraftRevision);
    EXPECT_FLOAT_EQ(3.5F, owner.state.sourceFixedLocalMasks.masks.front().exposureEv);
}

TEST_F(LocalMaskControllerTest, ListCommandsUseStableIdsAndAggregateUndoRedoIncludesGlobalState)
{
    ready();
    click("Linear");
    click("Apply");
    owner.finalTool();
    click("Radial");
    click("Apply");
    owner.finalTool();
    ASSERT_EQ(2U, owner.state.sourceFixedLocalMasks.masks.size());
    const auto first = owner.state.sourceFixedLocalMasks.masks[0].id,
               second = owner.state.sourceFixedLocalMasks.masks[1].id;
    click("Up");
    ASSERT_EQ(1U, owner.reorders.size());
    EXPECT_EQ(std::vector<core::types::LocalMaskId>({second, first}), owner.reorders.front().order);
    owner.finalTool();
    panel.findChild<QCheckBox*>(QStringLiteral("localMaskEnabled"))->click();
    ASSERT_EQ(1U, owner.toggles.size());
    EXPECT_EQ(second, owner.toggles.front().maskId);
    owner.finalTool();
    owner.undoStates.push_back(owner.state);
    owner.state.params.exposureEv = 1.75F;
    owner.changed();
    owner.editorEvent();
    owner.finalTool();
    click("Undo");
    ASSERT_EQ(1U, owner.undos.size());
    EXPECT_FLOAT_EQ(0, owner.state.params.exposureEv);
    owner.finalTool();
    click("Redo");
    ASSERT_EQ(1U, owner.redos.size());
    EXPECT_FLOAT_EQ(1.75F, owner.state.params.exposureEv);
    owner.finalTool();
    click("Delete");
    owner.finalTool();
    panel.findChild<QListWidget*>(QStringLiteral("localMaskList"))->setCurrentRow(0);
    click("Delete");
    EXPECT_EQ(2U, owner.deletes.size());
    EXPECT_TRUE(owner.state.sourceFixedLocalMasks.masks.empty());
    EXPECT_EQ(0, owner.legacyCalls);
}

TEST_F(LocalMaskControllerTest, PendingOwnDragKeepsPhysicalCameraAndReparentsNativeDetailRejectingOldReplay)
{
    ready();
    view.showSourcePixelsAt100Percent();
    ASSERT_FALSE(owner.details.empty());
    const auto oldParent = owner.preview.editableSource.frame->capturedContext;
    click("Linear");
    pointer(QEvent::MouseButtonPress, point(0.25, 0.5), Qt::LeftButton);
    pointer(QEvent::MouseMove, point(0.3, 0.5), Qt::LeftButton);
    owner.pending();
    EXPECT_FALSE(controller->readiness().parentReady);
    EXPECT_TRUE(controller->readiness().ownDraft);
    const double scale = view.presentationScale();
    view.resize(600, 450);
    view.setPresentationViewport(QRectF(30, 5, 500, 420));
    pointer(QEvent::MouseMove, point(0.35, 0.55), Qt::LeftButton);
    pointer(QEvent::MouseButtonRelease, point(0.35, 0.55), Qt::NoButton);
    ASSERT_EQ(2U, owner.updates.size());
    EXPECT_TRUE(owner.commits.empty());
    EXPECT_DOUBLE_EQ(scale, view.presentationScale());
    owner.finalTool();
    ASSERT_TRUE(controller->readiness().parentReady);
    const auto request = owner.details.back();
    ASSERT_TRUE(request.enabled);
    ASSERT_TRUE(request.exactParent);
    EXPECT_NE(oldParent.requestId, request.sourceFrameRequestId);
    EXPECT_EQ(owner.state.localMaskDraft->draftRevision, request.exactParent->context.draftIdentity->draftRevision);
    EXPECT_DOUBLE_EQ(scale, view.presentationScale());
    const auto& parent = *request.exactParent;
    auto context = parent.context;
    context.role = c::PreviewFrameRole::Detail;
    context.requestId = owner.detailId;
    const auto r = request.region;
    c::PreviewDetailFrameSnapshot child{owner.detailId,
                                        request.sourceFrameRequestId,
                                        context.photoId,
                                        context.contentRevision.develop,
                                        context.previewSequence,
                                        r,
                                        owner.pixels(r.width, r.height),
                                        context,
                                        c::PreviewFrameProjection{47, {800, 600}, {r.x, r.y, r.width, r.height}},
                                        parent};
    owner.preview.detail.frame = child;
    owner.previewEvent();
    EXPECT_TRUE(view.hasSourceDetailPreview());
    const auto oldChild = child;
    owner.pending();
    owner.finalTool();
    EXPECT_FALSE(controller->presentDetailPixels(oldChild, facade::toQImage(oldChild.frame)));
    auto oldContext = parent.context;
    EXPECT_FALSE(controller->presentToolPixels(oldContext, parent.projection, QImage(101, 77, QImage::Format_RGB32)));
    const auto freshSequence = owner.previewSequence;
    auto stale = c::PreviewPresentationEvent{{freshSequence - 1}, false, {}};
    owner.previewCallback(stale);
    EXPECT_TRUE(controller->readiness().parentReady);
    RecordProperty("devicePixelRatio", view.devicePixelRatioF());
    RecordProperty("physicalScale", view.presentationScale());
}

TEST_F(LocalMaskControllerTest, ManualPanAndIccReplacementKeepCameraWhileOldSourceAndTerminalAreRejected)
{
    const c::PreviewPresentationEvent queuedInitial{{++owner.previewSequence}, true, owner.preview};
    click("Tool");
    owner.previewCallback(queuedInitial);
    EXPECT_TRUE(controller->readiness().entered);
    owner.finalTool();
    view.zoomIn();
    view.zoomIn();
    const auto sendView = [&](QEvent::Type type, QPointF point, Qt::MouseButtons buttons) {
        QMouseEvent event(type,
                          point,
                          point,
                          view.mapToGlobal(point.toPoint()),
                          type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton,
                          buttons,
                          Qt::NoModifier);
        QApplication::sendEvent(&view, &event);
    };
    sendView(QEvent::MouseButtonPress, QPointF(250, 200), Qt::LeftButton);
    sendView(QEvent::MouseMove, QPointF(275, 215), Qt::LeftButton);
    sendView(QEvent::MouseButtonRelease, QPointF(275, 215), Qt::NoButton);
    const auto target = view.presentationImageRect();
    const auto scale = view.presentationScale();
    EXPECT_FALSE(view.isFitToWindow());
    owner.pending();
    owner.finalTool();
    EXPECT_EQ(target, view.presentationImageRect());
    EXPECT_DOUBLE_EQ(scale, view.presentationScale());
    const auto& frame = *owner.preview.editableSource.frame;
    QImage iccPixels(101, 77, QImage::Format_RGB32);
    iccPixels.fill(Qt::green);
    EXPECT_TRUE(controller->presentToolPixels(frame.capturedContext, *frame.frameProjection, iccPixels));
    EXPECT_EQ(target, view.presentationImageRect());
    EXPECT_DOUBLE_EQ(scale, view.presentationScale());
    auto wrongSource = frame.capturedContext;
    ++wrongSource.sourceBindingToken.value;
    EXPECT_FALSE(controller->presentToolPixels(wrongSource, *frame.frameProjection, iccPixels));
    c::PreviewPresentationEvent oldTerminal{{owner.previewSequence - 1}, false, {}};
    oldTerminal.editableSource = c::PreviewEditableSourceTransition{};
    oldTerminal.editableSource->terminal = c::PreviewTerminal{};
    owner.previewCallback(oldTerminal);
    EXPECT_TRUE(controller->readiness().parentReady);
    EXPECT_EQ(target, view.presentationImageRect());
}

TEST_F(LocalMaskControllerTest, InvalidatedOwnDraftCanOnlyBeCancelledAndSourceChangeEndsView)
{
    ready();
    click("Radial");
    exposure("0.75");
    const auto ownSession = owner.state.localMaskDraft->sessionId;
    owner.state.sourceProcessingAllowed = false;
    owner.state.localMaskDraft->invalidated = true;
    owner.state.localMaskMutationAvailable = false;
    owner.state.maskProjection.reset();
    owner.editorEvent();
    EXPECT_FALSE(controller->readiness().mutationReady);
    EXPECT_TRUE(controller->readiness().ownDraft);
    EXPECT_FALSE(panel.findChild<QLineEdit*>(QStringLiteral("localMaskExposure"))->isEnabled());
    EXPECT_FALSE(panel.findChild<QPushButton*>(QStringLiteral("localMaskApply"))->isEnabled());
    click("Apply");
    EXPECT_TRUE(owner.commits.empty());
    click("Cancel");
    ASSERT_EQ(1U, owner.cancels.size());
    EXPECT_EQ(ownSession, owner.cancels.front());
    owner.state.photoId = {9};
    owner.state.sourceProcessingAllowed = true;
    owner.editorEvent();
    EXPECT_FALSE(controller->readiness().entered);
    EXPECT_FALSE(controller->readiness().parentReady);
    EXPECT_EQ(0, owner.legacyCalls);
}

TEST_F(LocalMaskControllerTest, ExactChildRejectsMalformedAndDisabledRepliesWithoutReplacingValidPixels)
{
    ready();
    view.showSourcePixelsAt100Percent();
    const auto request = owner.details.back();
    ASSERT_TRUE(request.exactParent);
    auto context = request.exactParent->context;
    context.role = c::PreviewFrameRole::Detail;
    context.requestId = owner.detailId;
    const auto r = request.region;
    c::PreviewDetailFrameSnapshot child{owner.detailId,
                                        request.sourceFrameRequestId,
                                        context.photoId,
                                        context.contentRevision.develop,
                                        context.previewSequence,
                                        r,
                                        owner.pixels(r.width, r.height),
                                        context,
                                        c::PreviewFrameProjection{47, {800, 600}, {r.x, r.y, r.width, r.height}},
                                        request.exactParent};
    owner.preview.detail.frame = child;
    owner.previewEvent();
    ASSERT_TRUE(view.hasSourceDetailPreview());
    auto malformed = child;
    ++malformed.frameProjection->canonicalRegion.x;
    EXPECT_FALSE(controller->presentDetailPixels(malformed, facade::toQImage(child.frame)));
    malformed = child;
    malformed.capturedContext.reset();
    EXPECT_FALSE(controller->presentDetailPixels(malformed, facade::toQImage(child.frame)));
    malformed = child;
    malformed.capturedContext->sourceBindingToken.value += 1;
    EXPECT_FALSE(controller->presentDetailPixels(malformed, facade::toQImage(child.frame)));
    EXPECT_TRUE(view.hasSourceDetailPreview());
    owner.preview.detail.enabled = false;
    c::PreviewPresentationEvent disabled{{++owner.previewSequence}, false, owner.preview};
    disabled.detail = c::PreviewDetailTransition{};
    owner.previewCallback(disabled);
    EXPECT_FALSE(view.hasSourceDetailPreview());
    EXPECT_FALSE(controller->presentDetailPixels(child, facade::toQImage(child.frame)));
}

TEST_F(LocalMaskControllerTest, UnsubscribeAndDestructionBlockQueuedCallbacksAndCancelOnlyOwnSession)
{
    ready();
    click("Linear");
    const auto session = owner.state.localMaskDraft->sessionId;
    const auto editorCallback = owner.editorCallback;
    const auto previewCallback = owner.previewCallback;
    const c::EditorStateEvent editorEvent{{99}, false, owner.state};
    const c::PreviewPresentationEvent previewEvent{{99}, false, owner.preview};
    QTimer::singleShot(0, &panel, [=] {
        editorCallback(editorEvent);
        previewCallback(previewEvent);
    });
    controller.reset();
    EXPECT_FALSE(owner.editorSub->active);
    EXPECT_FALSE(owner.previewSub->active);
    ASSERT_EQ(1U, owner.cancels.size());
    EXPECT_EQ(session, owner.cancels.front());
    QApplication::processEvents();
    EXPECT_EQ(1U, owner.cancels.size());
    EXPECT_TRUE(owner.commits.empty());
}

TEST_F(LocalMaskControllerTest, HostHandshakeFlushesOnceAndDoesNotReportFailedDisableAsExit)
{
    controller->setHostManagedEntry(true);
    click("Tool");
    EXPECT_TRUE(owner.enables.empty());
    ASSERT_TRUE(controller->openTool());
    owner.finalTool();
    click("Linear");
    panel.findChild<QLineEdit*>(QStringLiteral("localMaskExposure"))->setText(QStringLiteral("2.25"));
    owner.prepareError = c::ClientError{c::ClientErrorCode::Conflict, "private disable diagnostic"};
    EXPECT_FALSE(controller->finishTool());
    EXPECT_TRUE(controller->readiness().entered);
    ASSERT_EQ(1U, owner.commits.size());
    ASSERT_EQ(1U, owner.updates.size());
    EXPECT_FLOAT_EQ(2.25F, owner.state.sourceFixedLocalMasks.masks.front().exposureEv);
    EXPECT_TRUE(controller->finishTool());
    EXPECT_FALSE(controller->readiness().entered);
    EXPECT_EQ(1U, owner.commits.size());
    EXPECT_EQ(1U, owner.updates.size());
}

TEST_F(LocalMaskControllerTest, HostHandshakePreservesInvalidAndForeignDraftWithoutImplicitCancel)
{
    ready();
    click("Linear");
    panel.findChild<QLineEdit*>(QStringLiteral("localMaskExposure"))->setText(QStringLiteral("nan"));
    EXPECT_FALSE(controller->finishTool());
    EXPECT_TRUE(owner.commits.empty());
    EXPECT_TRUE(owner.cancels.empty());
    EXPECT_TRUE(controller->readiness().ownDraft);
    EXPECT_TRUE(controller->finishTool(false));
    ASSERT_EQ(1U, owner.cancels.size());
    ASSERT_TRUE(controller->openTool());
    owner.state.localMaskDraft = c::LocalMaskDraftSnapshot{999, 1, owner.state.contentRevision, 47, {}, false, false};
    owner.editorEvent();
    const auto enables = owner.enables.size();
    EXPECT_FALSE(controller->finishTool());
    EXPECT_FALSE(controller->finishTool(false));
    EXPECT_EQ(1U, owner.cancels.size());
    EXPECT_TRUE(owner.commits.empty());
    EXPECT_EQ(enables, owner.enables.size());
}

TEST_F(LocalMaskControllerTest, LinearAndRadialDraftPendingKeepsPaintedPhotoWithoutAcceptedDetailAuthority)
{
    ready();
    const auto paintedPhoto = [this] {
        const auto image = view.grab().toImage();
        const auto target = view.presentationImageRect().intersected(QRectF(view.rect()));
        const auto sample =
            (target.topLeft() + QPointF(target.width() * 0.15, target.height() * 0.15)) * view.devicePixelRatioF();
        return image.pixelColor(sample.toPoint());
    };
    view.showSourcePixelsAt100Percent();
    for (const char* shape : {"Linear", "Radial"})
    {
        const auto previous = *owner.preview.editableSource.frame;
        ASSERT_EQ(QColor(Qt::blue), paintedPhoto());
        click(shape);
        ASSERT_TRUE(controller->readiness().ownDraft);
        const auto session = owner.state.localMaskDraft->sessionId;
        EXPECT_EQ(QColor(Qt::blue), paintedPhoto());
        EXPECT_FALSE(controller->readiness().parentReady);
        EXPECT_FALSE(view.hasSourceDetailPreview());
        exposure("1.25");
        owner.pending();
        EXPECT_EQ(QColor(Qt::blue), paintedPhoto());
        EXPECT_EQ(session, owner.state.localMaskDraft->sessionId);
        EXPECT_FALSE(controller->presentToolPixels(
            previous.capturedContext, *previous.frameProjection, facade::toQImage(previous.frame)));
        const auto scale = view.presentationScale();
        view.resize(600, 450);
        EXPECT_EQ(QColor(Qt::blue), paintedPhoto());
        EXPECT_DOUBLE_EQ(scale, view.presentationScale());
        EXPECT_TRUE(owner.commits.empty());
        owner.finalTool();
        EXPECT_TRUE(controller->readiness().parentReady);
        ASSERT_FALSE(owner.details.empty());
        EXPECT_NE(previous.capturedContext.requestId, owner.details.back().sourceFrameRequestId);
        click("Cancel");
        owner.finalTool();
    }
}

TEST_F(LocalMaskControllerTest, RetainedPixelsArePresentationOnlyAcrossCommitResizeAndIccButNotInvalidation)
{
    ready();
    view.zoomIn();
    view.zoomIn();
    const auto previous = *owner.preview.editableSource.frame;
    const auto scale = view.presentationScale();
    click("Linear");
    exposure("1.5");
    click("Apply");
    ASSERT_FALSE(owner.state.localMaskDraft);
    owner.pending();
    ASSERT_TRUE(controller->hasRetainedToolPresentation());
    EXPECT_FALSE(controller->readiness().parentReady);
    QImage monitorPixels = facade::toQImage(previous.frame);
    monitorPixels.fill(Qt::green);
    EXPECT_FALSE(controller->presentToolPixels(previous.capturedContext, *previous.frameProjection, monitorPixels));
    EXPECT_TRUE(
        controller->presentRetainedToolPixels(previous.capturedContext, *previous.frameProjection, monitorPixels));
    EXPECT_FALSE(view.hasSourceDetailPreview());
    view.resize(600, 450);
    EXPECT_DOUBLE_EQ(scale, view.presentationScale());
    EXPECT_TRUE(controller->hasRetainedToolPresentation());
    const auto painted = view.grab().toImage();
    const QPoint sample(painted.width() / 2, painted.height() / 2 - static_cast<int>(40 * view.devicePixelRatioF()));
    EXPECT_EQ(QColor(Qt::green), painted.pixelColor(sample));
    auto other = previous.capturedContext;
    ++other.requestId.value;
    EXPECT_FALSE(controller->presentRetainedToolPixels(other, *previous.frameProjection, monitorPixels));
    owner.finalTool();
    EXPECT_FALSE(
        controller->presentRetainedToolPixels(previous.capturedContext, *previous.frameProjection, monitorPixels));
    ++owner.preview.sourceBindingToken.value;
    owner.pending();
    EXPECT_FALSE(controller->hasRetainedToolPresentation());
    EXPECT_FALSE(
        controller->presentRetainedToolPixels(previous.capturedContext, *previous.frameProjection, monitorPixels));
    const auto cleared = view.grab().toImage();
    EXPECT_NE(QColor(Qt::green), cleared.pixelColor(sample));
}

TEST_F(LocalMaskControllerTest, RetainedPresentationRejectsBasisSourceAndForeignDraftBeforePublication)
{
    ready();
    const auto original = owner.state;
    const auto changeAndReject = [&](const std::function<void()>& change) {
        owner.state = original;
        owner.finalTool();
        change();
        owner.editorEvent();
        EXPECT_FALSE(controller->hasRetainedToolPresentation());
        const auto painted = view.grab().toImage();
        EXPECT_NE(QColor(Qt::blue), painted.pixelColor(painted.width() / 2, painted.height() / 2));
    };
    changeAndReject([&] { ++owner.state.maskProjection->projectionId; });
    changeAndReject([&] { ++owner.state.maskProjection->canonicalFullGeometry.width; });
    changeAndReject([&] { ++owner.state.maskProjection->sourceBasis.width; });
    changeAndReject([&] { owner.state.source->path = "C:/other.png"; });
    changeAndReject([&] { owner.state.sourceProcessingAllowed = false; });
    changeAndReject([&] {
        owner.state.localMaskDraft =
            c::LocalMaskDraftSnapshot{999, 1, owner.state.contentRevision, 47, {}, false, false};
        owner.state.anyEditActive = true;
    });
}

TEST_F(LocalMaskControllerTest, ExposureSliderPointerKeyboardAndExpandedTextPreserveDraftAndSingleApply)
{
    ready();
    panel.resize(350, 800);
    panel.show();
    QApplication::processEvents();
    click("Linear");
    auto* slider = panel.findChild<QSlider*>(QStringLiteral("localMaskExposureSlider"));
    ASSERT_NE(nullptr, slider);
    ASSERT_TRUE(slider->isEnabled());
    QKeyEvent right(QEvent::KeyPress, Qt::Key_Right, Qt::NoModifier);
    QApplication::sendEvent(slider, &right);
    ASSERT_EQ(1U, owner.updates.size());
    EXPECT_NEAR(0.01F, owner.state.localMaskDraft->projectedMask.exposureEv, 0.0001F);
    QStyleOptionSlider option;
    option.initFrom(slider);
    option.orientation = Qt::Horizontal;
    option.minimum = slider->minimum();
    option.maximum = slider->maximum();
    option.sliderPosition = slider->sliderPosition();
    option.sliderValue = slider->value();
    const auto handle = slider->style()->subControlRect(QStyle::CC_Slider, &option, QStyle::SC_SliderHandle, slider);
    const auto send = [&](QEvent::Type type, QPointF point, Qt::MouseButtons buttons) {
        QMouseEvent event(type,
                          point,
                          point,
                          slider->mapToGlobal(point.toPoint()),
                          type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton,
                          buttons,
                          Qt::NoModifier);
        QApplication::sendEvent(slider, &event);
    };
    const QPoint target(
        QStyle::sliderPositionFromValue(slider->minimum(), slider->maximum(), 150, slider->width() - handle.width()) +
            handle.width() / 2,
        handle.center().y());
    send(QEvent::MouseButtonPress, handle.center(), Qt::LeftButton);
    send(QEvent::MouseMove, target, Qt::LeftButton);
    send(QEvent::MouseButtonRelease, target, Qt::NoButton);
    EXPECT_NEAR(1.5F, owner.state.localMaskDraft->projectedMask.exposureEv, 0.05F);
    EXPECT_TRUE(owner.commits.empty());
    const auto count = owner.updates.size();
    owner.editorEvent();
    owner.previewEvent();
    EXPECT_EQ(count, owner.updates.size());
    auto* field = panel.findChild<QLineEdit*>(QStringLiteral("localMaskExposure"));
    slider->setValue(70);
    EXPECT_FLOAT_EQ(0.7F, owner.state.localMaskDraft->projectedMask.exposureEv);
    EXPECT_EQ(QStringLiteral("0.70"), field->text());
    exposure("0.123456789");
    EXPECT_FLOAT_EQ(0.123456789F, owner.state.localMaskDraft->projectedMask.exposureEv);
    EXPECT_NE(QStringLiteral("0.12"), field->text());
    ASSERT_TRUE(panel.exposureValue());
    EXPECT_FLOAT_EQ(owner.state.localMaskDraft->projectedMask.exposureEv, *panel.exposureValue());
    exposure("12.75");
    EXPECT_FLOAT_EQ(12.75F, owner.state.localMaskDraft->projectedMask.exposureEv);
    EXPECT_LT(slider->value(), slider->maximum());
    field->setText(QStringLiteral("nan"));
    owner.pending();
    click("Apply");
    EXPECT_EQ(QStringLiteral("nan"), field->text());
    EXPECT_TRUE(owner.commits.empty());
    ASSERT_TRUE(owner.state.localMaskDraft);
    field->setText(QStringLiteral("20.25"));
    click("Apply");
    ASSERT_EQ(1U, owner.commits.size());
    ASSERT_EQ(1U, owner.state.sourceFixedLocalMasks.masks.size());
    EXPECT_FLOAT_EQ(20.25F, owner.state.sourceFixedLocalMasks.masks.front().exposureEv);
}

TEST_F(LocalMaskControllerTest, ExposureSliderKeepsVeryLargeFiniteValuesAndFloatBoundaryRoundTrip)
{
    ready();
    click("Linear");
    exposure("3e38");
    ASSERT_TRUE(owner.state.localMaskDraft);
    EXPECT_GT(owner.state.localMaskDraft->projectedMask.exposureEv, 1e38F);
    auto* slider = panel.findChild<QSlider*>(QStringLiteral("localMaskExposureSlider"));
    ASSERT_NE(nullptr, slider);
    QKeyEvent left(QEvent::KeyPress, Qt::Key_Left, Qt::NoModifier);
    QApplication::sendEvent(slider, &left);
    EXPECT_TRUE(std::isfinite(owner.state.localMaskDraft->projectedMask.exposureEv));
    EXPECT_GT(owner.state.localMaskDraft->projectedMask.exposureEv, 1e38F);
    exposure("3.4028234663852886e38");
    EXPECT_FLOAT_EQ(std::numeric_limits<float>::max(), owner.state.localMaskDraft->projectedMask.exposureEv);
    QKeyEvent home(QEvent::KeyPress, Qt::Key_Home, Qt::NoModifier);
    QApplication::sendEvent(slider, &home);
    EXPECT_FLOAT_EQ(-std::numeric_limits<float>::max(), owner.state.localMaskDraft->projectedMask.exposureEv);
    click("Apply");
    ASSERT_EQ(1U, owner.commits.size());
    EXPECT_FLOAT_EQ(-std::numeric_limits<float>::max(), owner.state.sourceFixedLocalMasks.masks.front().exposureEv);
}

TEST(LocalMaskCapabilityTest, EntryWaitsForInitialPreviewRatherThanAssumingNoConflictingTool)
{
    MaskOwner owner;
    PreviewWidget view;
    LocalMaskOverlay overlay(view);
    LocalMaskPanel panel;
    owner.preview.cropEditing.enabled = true;
    LocalMaskController controller(owner, owner, owner, panel, overlay, view, &owner, &owner);
    auto* tool = panel.findChild<QPushButton*>(QStringLiteral("localMaskTool"));
    EXPECT_FALSE(controller.readiness().entryAllowed);
    tool->click();
    EXPECT_TRUE(owner.enables.empty());
    owner.previewEvent();
    EXPECT_FALSE(controller.readiness().entryAllowed);
    tool->click();
    EXPECT_TRUE(owner.enables.empty());
    owner.preview.cropEditing.enabled = false;
    owner.previewEvent();
    EXPECT_TRUE(controller.readiness().entryAllowed);
    tool->click();
    ASSERT_EQ(1U, owner.enables.size());
}

TEST(LocalMaskCapabilityTest, MissingOptionalClientsLeaveEntryDisabled)
{
    MaskOwner owner;
    PreviewWidget view;
    LocalMaskOverlay overlay(view);
    LocalMaskPanel panel;
    LocalMaskController controller(owner, owner, owner, panel, overlay, view);
    EXPECT_FALSE(controller.readiness().entryAllowed);
    panel.findChild<QPushButton*>(QStringLiteral("localMaskTool"))->click();
    EXPECT_TRUE(owner.enables.empty());
}

}  // namespace
}  // namespace flexraw::ui::editor
