#include <algorithm>
#include <array>
#include <functional>
#include <memory>
#include <span>
#include <vector>

#include <QColor>
#include <QColorSpace>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QThread>

#include <gtest/gtest.h>

#include "catalog_database.h"
#include "catalog_develop_repository.h"
#include "catalog_orchestrator.h"
#include "compute_permit_pool.h"
#include "develop_processing.h"
#include "editor_orchestrator.h"
#include "geometry_qt_adapter.h"
#include "local_mask_geometry.h"
#include "preview_cache.h"
#include "preview_orchestrator.h"
#include "preview_pipeline.h"
#include "preview_projection.h"
#include "test_application.h"
#include "thumbnail_preview.h"

namespace flexraw::core::orchestration
{
namespace
{

// 목적: 실제 owner/worker event를 처리하며 bounded completion 대기
// 입력: 조건과 timeout
// 출력: 시간 내 충족 여부
bool waitForMaskedPreview(const std::function<bool()>& ready, int timeout = 5000)
{
    QElapsedTimer timer;
    timer.start();
    while (!ready() && timer.elapsed() < timeout)
    {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        QThread::msleep(1);
    }
    return ready();
}

class LocalMaskPreviewTest : public ::testing::Test
{
protected:
    // 목적: 실제 raster file/hash/basis와 두 analytic mask를 가진 request 생성
    // 입력: 없음
    // 출력: source와 독립적인 FilePreviewPipeline test fixture
    void SetUp() override
    {
        (void)test::application();
        ASSERT_TRUE(directory.isValid());
        path = QDir(directory.path()).filePath(QStringLiteral("source.bmp"));
        source = QImage(97, 73, QImage::Format_RGBA8888);
        for (int y = 0; y < source.height(); ++y)
        {
            for (int x = 0; x < source.width(); ++x)
            {
                source.setPixelColor(
                    x, y, QColor((x * 17 + y * 3) % 220 + 7, (x * 7 + y * 19) % 220 + 7, (x * 23 + y * 11) % 220 + 7));
            }
        }
        ASSERT_TRUE(source.save(path, "BMP"));
        QFile file(path);
        ASSERT_TRUE(file.open(QIODevice::ReadOnly));
        const QFileInfo info(path);
        const types::SourceFingerprint fingerprint{
            info.size(),
            info.lastModified().toMSecsSinceEpoch(),
            QCryptographicHash::hash(file.readAll(), QCryptographicHash::Sha256)};
        request = {{{}, path, 1},
                   {path, QStringLiteral("bmp"), QStringLiteral("source.bmp"), types::SupportedFileKind::RasterImage},
                   {37, 29},
                   {},
                   1};
        request.sourceReadContext = PreviewSourceReadContext{
            1, QStringLiteral("masked-preview-session"), path, preview::capturePreviewSourceBinding(path, fingerprint)};
        ASSERT_TRUE(request.sourceReadContext->binding);
        types::LocalMaskSourceBasis basis{info.size(), info.lastModified().toMSecsSinceEpoch(), {}, 97, 73, 1};
        basis.sha256.emplace();
        std::copy_n(reinterpret_cast<const std::uint8_t*>(fingerprint.sha256.constData()), 32, basis.sha256->begin());
        request.localMasks.sourceBasis = basis;
        types::LocalMaskId first;
        types::LocalMaskId second;
        first.bytes.back() = 1;
        second.bytes.back() = 2;
        request.localMasks.masks = {
            {first, true, types::LinearGradientMask{{-0.1, 0.2}, {0.8, 0.9}, false}, 0.8F},
            {second, true, types::RadialGradientMask{{0.4, 0.6}, 0.31, 0.23, 0.7, 0.6, true}, -0.35F}};
        cacheRoot = QDir(directory.path()).filePath(QStringLiteral("cache"));
    }

    // 목적: 새 Qt bridge를 사용하지 않고 neutral C1와 같은 input pixels로 reference 조립
    // 입력: request와 native/full source 사용 여부
    // 출력: public neutral 처리에서 얻은 crop core
    QImage reference(const PreviewRequest& input, bool native = false)
    {
        QImage proxy = native ? source : source.scaled(input.targetSize, Qt::KeepAspectRatio, Qt::SmoothTransformation);
        if (input.renderMode == PreviewRenderMode::Interactive)
        {
            proxy = proxy.scaled(std::max(1, proxy.width() / 2),
                                 std::max(1, proxy.height() / 2),
                                 Qt::IgnoreAspectRatio,
                                 Qt::FastTransformation);
        }
        const auto rotated = geometry::qt_adapter::applyRightAngleRotation(proxy, input.params.rightAngleRotation);
        const auto full = geometry::resolveRightAngleOutputSize(97, 73, input.params.rightAngleRotation);
        EXPECT_TRUE(rotated.has_value());
        EXPECT_TRUE(full.hasValue());
        if (!rotated || full.hasError())
            return {};
        const auto plan = geometry::resolvePreviewProjectionPlan(
            full.value(),
            {static_cast<std::uint32_t>(rotated->width()), static_cast<std::uint32_t>(rotated->height())},
            input.params.crop,
            develop::requiredDevelopInputHalo(input.params));
        EXPECT_TRUE(plan.hasValue());
        if (plan.hasError())
            return {};
        const auto& p = plan.value();
        const QImage normalized = rotated->convertToFormat(QImage::Format_RGBA8888);
        QImage projected(
            static_cast<int>(p.inputSize.width), static_cast<int>(p.inputSize.height), QImage::Format_RGBA8888);
        const auto sourceView = image::ConstRgba8ImageView::create(
            normalized.width(),
            normalized.height(),
            normalized.bytesPerLine(),
            {normalized.constBits(), static_cast<std::size_t>(normalized.sizeInBytes())});
        auto projectedView =
            image::MutableRgba8ImageView::create(projected.width(),
                                                 projected.height(),
                                                 projected.bytesPerLine(),
                                                 {projected.bits(), static_cast<std::size_t>(projected.sizeInBytes())});
        EXPECT_TRUE(sourceView && projectedView);
        if (!sourceView || !projectedView)
            return {};
        EXPECT_TRUE(geometry::applyPreviewProjection(*sourceView, *projectedView, p).hasValue());
        std::vector<develop::LocalExposureAdjustment> adjustments;
        for (const auto& mask : input.localMasks.masks)
        {
            const auto geometry =
                geometry::projectLocalMaskGeometry(mask.geometry, 97, 73, input.params.rightAngleRotation);
            EXPECT_TRUE(geometry.hasValue());
            if (geometry.hasError())
                return {};
            if (mask.enabled)
                adjustments.push_back({geometry.value(), mask.exposureEv});
        }
        QImage output(projected.size(), QImage::Format_RGBA8888);
        const auto neutralSource = image::ConstRgba8ImageView::create(
            projected.width(),
            projected.height(),
            projected.bytesPerLine(),
            {projected.constBits(), static_cast<std::size_t>(projected.sizeInBytes())});
        auto destination =
            image::MutableRgba8ImageView::create(output.width(),
                                                 output.height(),
                                                 output.bytesPerLine(),
                                                 {output.bits(), static_cast<std::size_t>(output.sizeInBytes())});
        const develop::LocalExposureGridFieldView field{
            adjustments, full.value(), {p.canonicalRegion, p.outputSize, p.outputInInput}};
        EXPECT_TRUE(develop::applyDevelop(*neutralSource, *destination, input.params, field, 1).hasValue());
        return output.copy(p.outputInInput.x, p.outputInInput.y, p.outputInInput.width, p.outputInInput.height);
    }

    QTemporaryDir directory;
    QString path;
    QString cacheRoot;
    QImage source;
    PreviewRequest request;
};

TEST_F(LocalMaskPreviewTest, ExactRecipeSurvivesColdMemoryDiskAndInteractiveWithRotationCropAndHalo)
{
    request.params.rightAngleRotation = types::RightAngleRotation::Clockwise90;
    request.params.crop = {0.1, 0.2, 0.8, 0.9};
    request.params.contrast = 0.2F;
    request.params.saturation = 0.13F;
    request.params.hsl.channels[0] = {0.13F, -0.2F, 0.1F};
    request.params.hsl.channels[4] = {-0.1F, 0.15F, -0.1F};
    request.params.luminanceNoiseReduction = 0.2F;
    request.params.colorNoiseReduction = 0.15F;
    request.params.clarity = 0.2F;
    request.params.sharpeningAmount = 0.25F;
    request.params.sharpeningRadius = 2.0F;
    ComputePermitPool permits(4);
    FilePreviewPipeline pipeline(cacheRoot, permits);
    const types::CancellationSource cancellation;
    const auto cold = pipeline.render(request, PreviewTier::Standard, cancellation.token());
    ASSERT_TRUE(cold.hasValue()) << cold.error().message.toStdString();
    ASSERT_TRUE(cold.value().samplingGeometry);
    EXPECT_EQ(cold.value().samplingGeometry->canonicalFullGeometry, (types::PixelSize{73, 97}));
    EXPECT_EQ(cold.value().samplingGeometry->frameRegion, (types::PixelRect{7, 19, 52, 69}));
    EXPECT_EQ(cold.value().image, reference(request));
    auto global = request;
    global.localMasks = {};
    EXPECT_NE(cold.value().image, reference(global));
    EXPECT_EQ(cold.value().histogram.pixelCount, cold.value().image.width() * cold.value().image.height());
    const auto memory = pipeline.render(request, PreviewTier::Standard, cancellation.token());
    ASSERT_TRUE(memory.hasValue());
    EXPECT_TRUE(memory.value().stats.sourceCacheHit);
    EXPECT_EQ(memory.value().image, cold.value().image);
    FilePreviewPipeline reload(cacheRoot, permits);
    const auto disk = reload.render(request, PreviewTier::Standard, cancellation.token());
    ASSERT_TRUE(disk.hasValue());
    EXPECT_TRUE(disk.value().stats.sourceCacheHit);
    EXPECT_EQ(disk.value().image, cold.value().image);
    EXPECT_EQ(disk.value().sourceBinding, request.sourceReadContext->binding);
    request.renderMode = PreviewRenderMode::Interactive;
    const auto interactive = reload.render(request, PreviewTier::Standard, cancellation.token());
    ASSERT_TRUE(interactive.hasValue());
    EXPECT_EQ(interactive.value().image, reference(request));
    EXPECT_EQ(interactive.value().samplingGeometry, cold.value().samplingGeometry);
    EXPECT_EQ(interactive.value().histogram.pixelCount, 0);
    EXPECT_EQ(permits.snapshot().permitsInUse, 0);
}

TEST_F(LocalMaskPreviewTest, NativeNormalAndUncroppedToolDetailMatchSameInputCore)
{
    request.params.rightAngleRotation = types::RightAngleRotation::Clockwise90;
    request.params.crop = {0.1, 0.2, 0.8, 0.9};
    request.params.clarity = 0.3F;
    request.params.luminanceNoiseReduction = 0.2F;
    request.params.sharpeningAmount = 0.25F;
    request.params.sharpeningRadius = 2.0F;
    ComputePermitPool permits(4);
    FilePreviewPipeline pipeline(cacheRoot, permits);
    const types::CancellationSource cancellation;
    const auto committed = request.params;
    for (const bool tool : {false, true})
    {
        auto fullRequest = request;
        fullRequest.targetSize = {97, 97};
        fullRequest.role = tool ? client::PreviewFrameRole::EditableTool : client::PreviewFrameRole::Normal;
        if (tool)
            fullRequest.params.crop = {};
        const QImage expected = reference(fullRequest, true);
        ASSERT_FALSE(expected.isNull());
        const auto full = pipeline.render(fullRequest, PreviewTier::Standard, cancellation.token());
        ASSERT_TRUE(full.hasValue()) << full.error().message.toStdString();
        EXPECT_EQ(full.value().image, expected);
        for (const PreviewDetailRegion region : {PreviewDetailRegion{0, 0, 8, 9},
                                                 {static_cast<std::uint32_t>(expected.width() - 8),
                                                  static_cast<std::uint32_t>(expected.height() - 9),
                                                  8,
                                                  9}})
        {
            auto detailRequest = fullRequest;
            detailRequest.role = client::PreviewFrameRole::Detail;
            detailRequest.detailRegion = region;
            detailRequest.targetSize = {8, 9};
            const auto detail = pipeline.render(detailRequest, PreviewTier::Standard, cancellation.token());
            ASSERT_TRUE(detail.hasValue()) << detail.error().message.toStdString();
            ASSERT_TRUE(detail.value().samplingGeometry);
            const auto origin = tool ? types::PixelRect{0, 0, 73, 97} : types::PixelRect{7, 19, 52, 69};
            EXPECT_EQ(detail.value().samplingGeometry->frameRegion,
                      (types::PixelRect{origin.x + region.x, origin.y + region.y, 8, 9}));
            EXPECT_EQ(detail.value().image, expected.copy(region.x, region.y, 8, 9));
        }
    }
    EXPECT_EQ(request.params, committed);
    EXPECT_EQ(permits.snapshot().permitsInUse, 0);
}

TEST_F(LocalMaskPreviewTest, RejectsUnboundWrongBasisAndInvalidZeroEffectWithoutGlobalFallback)
{
    const auto original = request;
    ComputePermitPool permits(1);
    FilePreviewPipeline pipeline(cacheRoot, permits);
    const types::CancellationSource cancellation;
    auto expectFailure = [&](types::ErrorCode code) {
        const auto result = pipeline.render(request, PreviewTier::Standard, cancellation.token());
        ASSERT_TRUE(result.hasError());
        EXPECT_EQ(result.error().code, code);
    };
    request.sourceReadContext.reset();
    expectFailure(types::ErrorCode::Conflict);
    request = original;
    request.localMasks.sourceBasis->sha256->back() ^= 1;
    expectFailure(types::ErrorCode::Conflict);
    request = original;
    request.localMasks.sourceBasis->width++;
    expectFailure(types::ErrorCode::Conflict);
    request = original;
    request.localMasks.sourceBasis->orientation = 6;
    expectFailure(types::ErrorCode::Conflict);
    request = original;
    request.localMasks.masks[0].geometry = types::LinearGradientMask{{0.5, 0.5}, {0.5, 0.5}, false};
    request.localMasks.masks[0].exposureEv = 0.0F;
    expectFailure(types::ErrorCode::InvalidArgument);
    request = original;
    const auto thumbnail = pipeline.render(request, PreviewTier::Thumbnail, cancellation.token());
    ASSERT_TRUE(thumbnail.hasError());
    EXPECT_EQ(thumbnail.error().code, types::ErrorCode::UnsupportedFormat);
    request.localMasks.sourceBasis->modifiedAtMs++;
    EXPECT_TRUE(pipeline.render(request, PreviewTier::Standard, cancellation.token()).hasValue());
}

TEST_F(LocalMaskPreviewTest, DisabledAndZeroRecipeStillValidateBasisAndPreserveGlobalPixels)
{
    request.localMasks.masks[0].enabled = false;
    request.localMasks.masks[1].exposureEv = 0.0F;
    ComputePermitPool permits(1);
    FilePreviewPipeline pipeline(cacheRoot, permits);
    const types::CancellationSource cancellation;
    const auto actual = pipeline.render(request, PreviewTier::Standard, cancellation.token());
    ASSERT_TRUE(actual.hasValue());
    auto global = request;
    global.localMasks = {};
    auto referenceImage = reference(global);
    referenceImage.setColorSpace(QColorSpace(QColorSpace::SRgb));
    EXPECT_EQ(actual.value().image.convertToFormat(QImage::Format_RGBA8888), referenceImage);
    request.localMasks.sourceBasis->height++;
    const auto invalid = pipeline.render(request, PreviewTier::Standard, cancellation.token());
    ASSERT_TRUE(invalid.hasError());
    EXPECT_EQ(invalid.error().code, types::ErrorCode::Conflict);
}

TEST_F(LocalMaskPreviewTest, RasterWorkerPublishesOnlyProcessedStandardAndOneTerminal)
{
    ComputePermitPool permits(2);
    PreviewOrchestrator owner(std::make_unique<FilePreviewPipeline>(cacheRoot, permits));
    std::vector<PreviewResult> frames;
    std::vector<PreviewIssue> failures;
    int completed = 0;
    QObject::connect(
        &owner, &PreviewOrchestrator::previewUpdated, &owner, [&](const auto& frame) { frames.push_back(frame); });
    QObject::connect(
        &owner, &PreviewOrchestrator::previewFailed, &owner, [&](const auto& issue) { failures.push_back(issue); });
    QObject::connect(&owner, &PreviewOrchestrator::previewCompleted, &owner, [&](auto) { ++completed; });
    request.progression = PreviewProgression::Progressive;
    request.photo.localMaskRevision = 7;
    request.photo.maskEditSessionId = 11;
    request.photo.maskDraftRevision = 3;
    const auto submitted = owner.submitPreview(request);
    ASSERT_TRUE(submitted.hasValue());
    ASSERT_TRUE(waitForMaskedPreview([&] { return completed != 0 || !failures.empty(); }));
    ASSERT_TRUE(failures.empty());
    ASSERT_EQ(frames.size(), 1U);
    EXPECT_EQ(frames[0].tier, PreviewTier::Standard);
    EXPECT_EQ(frames[0].requestId, submitted.value());
    EXPECT_EQ(frames[0].image, reference(request));
    ASSERT_TRUE(frames[0].capturedContext);
    EXPECT_EQ(frames[0].capturedContext->contentRevision.localMasks.value, 7U);
    EXPECT_EQ(frames[0].capturedContext->draftIdentity, (client::PreviewDraftIdentity{11, 3}));
    EXPECT_EQ(completed, 1);
}

TEST_F(LocalMaskPreviewTest, RealEditorDraftToolDetailCommitAndBeforePreserveRecipeAndCapturedIdentity)
{
    CatalogOrchestrator catalog;
    const QString catalogPath = QDir(directory.path()).filePath(QStringLiteral("library.db"));
    ASSERT_TRUE(catalog.openCatalog(catalogPath).hasValue());
    const auto registered = catalog.registerPhoto({request.source, types::FileScanStatus::Ready});
    ASSERT_TRUE(registered.hasValue());
    const auto photoId = registered.value();
    ASSERT_TRUE(waitForMaskedPreview([&] {
        const auto photo = catalog.resolvePhoto(photoId);
        return photo.hasValue() && types::hasSourceContentHash(photo.value().photo.fingerprint);
    }));
    request.params.crop = {0.1, 0.2, 0.8, 0.9};
    request.params.rightAngleRotation = types::RightAngleRotation::Clockwise90;
    {
        auto database = catalog::CatalogDatabase::open(catalogPath);
        ASSERT_TRUE(database.hasValue());
        catalog::CatalogDevelopRepository recipes(*database.value());
        ASSERT_TRUE(recipes.saveRecipeState(photoId, {request.params, request.localMasks}, 0).hasValue());
    }
    ComputePermitPool permits(4);
    PreviewOrchestrator preview(std::make_unique<FilePreviewPipeline>(cacheRoot, permits));
    EditorOrchestrator editor(preview, catalog, client::EditorPersistenceMode::ExplicitOnly, nullptr, true);
    ASSERT_TRUE(editor.selectCatalogPhoto(photoId, request.targetSize).hasValue());
    ASSERT_TRUE(waitForMaskedPreview([&] { return editor.editorSnapshot().maskProjection.has_value(); }));
    const auto baseline = editor.editorSnapshot();
    ASSERT_TRUE(editor.setPreviewEditableSource({true}).hasValue());
    ASSERT_TRUE(waitForMaskedPreview(
        [&] { return editor.previewExactDetailParent(client::PreviewFrameRole::EditableTool).has_value(); }));
    const auto oldParent = *editor.previewExactDetailParent(client::PreviewFrameRole::EditableTool);
    const auto started = editor.beginLocalMaskEdit({{baseline.photoId, baseline.contentRevision},
                                                    baseline.maskProjection->projectionId,
                                                    request.localMasks.masks[0].id,
                                                    client::NewLocalMaskKind::LinearGradient});
    ASSERT_TRUE(started.hasValue());
    const auto session = started.value().localMaskDraft->sessionId;
    for (const float ev : {0.1F, 0.5F, 0.9F})
    {
        const auto draft = *editor.editorSnapshot().localMaskDraft;
        ASSERT_TRUE(
            editor.updateLocalMaskDraft({draft.sessionId, draft.draftRevision, draft.projectionId, std::nullopt, ev})
                .hasValue());
    }
    ASSERT_TRUE(waitForMaskedPreview([&] {
        const auto parent = editor.previewExactDetailParent(client::PreviewFrameRole::EditableTool);
        return parent && parent->context.draftIdentity == client::PreviewDraftIdentity{session, 3};
    }));
    const auto parent = *editor.previewExactDetailParent(client::PreviewFrameRole::EditableTool);
    EXPECT_EQ(parent.projection.projectionId, oldParent.projection.projectionId);
    EXPECT_NE(parent.context.requestId, oldParent.context.requestId);
    EXPECT_EQ(editor.editorSnapshot().contentRevision, baseline.contentRevision);
    std::optional<PreviewResult> detail;
    QObject observer;
    QObject::connect(
        &editor, &EditorOrchestrator::previewDetailUpdated, &observer, [&](const auto& value) { detail = value; });
    const auto submitted = editor.setPreviewDetail({true, {}, {0, 0, 8, 9}, parent});
    ASSERT_TRUE(submitted.hasValue());
    ASSERT_TRUE(waitForMaskedPreview([&] { return detail.has_value(); }));
    ASSERT_TRUE(detail->frameProjection);
    EXPECT_EQ(detail->frameProjection->canonicalRegion, (types::PixelRect{0, 0, 8, 9}));
    EXPECT_EQ(detail->exactParent, parent);
    EXPECT_EQ(detail->capturedContext, submitted.value().activeCapturedContext);
    auto expected = request;
    expected.params.crop = {};
    expected.localMasks.masks[0].exposureEv = 0.9F;
    EXPECT_EQ(detail->image, reference(expected, true).copy(0, 0, 8, 9));
    const auto stale = editor.setPreviewDetail({true, {}, {0, 0, 8, 9}, oldParent});
    ASSERT_TRUE(stale.hasError());
    EXPECT_EQ(stale.error().code, client::ClientErrorCode::Conflict);
    const auto draft = *editor.editorSnapshot().localMaskDraft;
    const auto committed = editor.commitLocalMaskEdit(
        {draft.sessionId, draft.baseContentRevision, draft.draftRevision, draft.projectionId});
    ASSERT_TRUE(committed.hasValue());
    EXPECT_EQ(committed.value().contentRevision.develop, baseline.contentRevision.develop);
    EXPECT_EQ(committed.value().contentRevision.localMasks.value, baseline.contentRevision.localMasks.value + 1);
    EXPECT_EQ(committed.value().params, baseline.params);
    ASSERT_TRUE(editor.saveDevelopState().hasValue());
    {
        auto database = catalog::CatalogDatabase::open(catalogPath);
        ASSERT_TRUE(database.hasValue());
        const auto saved = catalog::CatalogDevelopRepository(*database.value()).loadRecipeState(photoId);
        ASSERT_TRUE(saved.hasValue() && saved.value());
        EXPECT_EQ(saved.value()->recipe.localMasks.masks[0].exposureEv, 0.9F);
        EXPECT_EQ(saved.value()->recipe.params, request.params);
    }
    std::optional<PreviewResult> before;
    QObject::connect(
        &editor, &EditorOrchestrator::previewComparisonUpdated, &observer, [&](const auto& value) { before = value; });
    ASSERT_TRUE(editor.setPreviewComparison({true}).hasValue());
    ASSERT_TRUE(waitForMaskedPreview([&] { return before.has_value(); }));
    auto beforeInput = request;
    beforeInput.params = {};
    beforeInput.localMasks = {};
    auto defaultPixels = reference(beforeInput);
    defaultPixels.setColorSpace(QColorSpace(QColorSpace::SRgb));
    EXPECT_EQ(before->tier, PreviewTier::Standard);
    EXPECT_EQ(before->image.convertToFormat(QImage::Format_RGBA8888), defaultPixels);
    EXPECT_EQ(editor.editorSnapshot().sourceFixedLocalMasks.masks[0].exposureEv, 0.9F);
}

TEST(LocalMaskRawPreviewTest, ProcessesExternalBoundRawAcrossFinalInteractiveAndNativeDetail)
{
    const QString path = qEnvironmentVariable("FLEXRAW_TEST_RAW");
    if (path.isEmpty())
    {
        GTEST_SKIP() << "Set FLEXRAW_TEST_RAW to an external RAW fixture.";
    }
    (void)test::application();
    const QSize target{384, 256};
    const auto decoded = preview::loadStandardRawPreviewSource(path, target);
    ASSERT_TRUE(decoded.hasValue()) << decoded.error().message.toStdString();
    ASSERT_TRUE(decoded.value().sourceGrid);
    const auto grid = *decoded.value().sourceGrid;
    QFile file(path);
    ASSERT_TRUE(file.open(QIODevice::ReadOnly));
    QCryptographicHash hash(QCryptographicHash::Sha256);
    ASSERT_TRUE(hash.addData(&file));
    const QFileInfo info(path);
    const types::SourceFingerprint fingerprint{info.size(), info.lastModified().toMSecsSinceEpoch(), hash.result()};
    PreviewRequest request{
        {{}, path, 1}, {path, info.suffix(), info.fileName(), types::SupportedFileKind::Raw}, target, {}, 1};
    request.sourceReadContext = PreviewSourceReadContext{
        1, QStringLiteral("raw-mask-fixture"), path, preview::capturePreviewSourceBinding(path, fingerprint)};
    types::LocalMaskSourceBasis basis{info.size(),
                                      info.lastModified().toMSecsSinceEpoch(),
                                      {},
                                      grid.orientedFullGeometry.width,
                                      grid.orientedFullGeometry.height,
                                      grid.sourceOrientation};
    basis.sha256.emplace();
    std::copy_n(reinterpret_cast<const std::uint8_t*>(fingerprint.sha256.constData()), 32, basis.sha256->begin());
    types::LocalMaskId id;
    id.bytes.back() = 1;
    request.localMasks = {basis, {{id, true, types::LinearGradientMask{{-1.0, 0.5}, {0.0, 0.5}, false}, 0.6F}}};
    request.params.rightAngleRotation = types::RightAngleRotation::Clockwise90;
    request.params.crop = {0.1, 0.2, 0.8, 0.9};
    request.params.clarity = 0.2F;
    request.params.sharpeningAmount = 0.2F;
    request.params.sharpeningRadius = 2.0F;
    QTemporaryDir directory;
    ComputePermitPool permits(1);
    FilePreviewPipeline pipeline(directory.path(), permits);
    const types::CancellationSource cancellation;
    const auto final = pipeline.render(request, PreviewTier::Standard, cancellation.token());
    ASSERT_TRUE(final.hasValue()) << final.error().message.toStdString();
    ASSERT_TRUE(final.value().samplingGeometry);
    auto global = request;
    global.localMasks = {};
    const auto control = pipeline.render(global, PreviewTier::Standard, cancellation.token());
    ASSERT_TRUE(control.hasValue());
    EXPECT_NE(final.value().image, control.value().image);
    EXPECT_EQ(final.value().sourceBinding, request.sourceReadContext->binding);
    request.renderMode = PreviewRenderMode::Interactive;
    const auto interactive = pipeline.render(request, PreviewTier::Standard, cancellation.token());
    ASSERT_TRUE(interactive.hasValue());
    EXPECT_EQ(interactive.value().samplingGeometry, final.value().samplingGeometry);
    EXPECT_EQ(interactive.value().histogram.pixelCount, 0);
    request.renderMode = PreviewRenderMode::Final;
    request.role = client::PreviewFrameRole::Detail;
    request.detailRegion = PreviewDetailRegion{3, 5, 11, 13};
    request.targetSize = {11, 13};
    const auto detail = pipeline.render(request, PreviewTier::Standard, cancellation.token());
    ASSERT_TRUE(detail.hasValue()) << detail.error().message.toStdString();
    ASSERT_TRUE(detail.value().samplingGeometry);
    const auto region = final.value().samplingGeometry->frameRegion;
    EXPECT_EQ(detail.value().samplingGeometry->frameRegion, (types::PixelRect{region.x + 3, region.y + 5, 11, 13}));
    EXPECT_EQ(detail.value().image.size(), QSize(11, 13));
    EXPECT_EQ(permits.snapshot().permitsInUse, 0);
}

}  // namespace
}  // namespace flexraw::core::orchestration
