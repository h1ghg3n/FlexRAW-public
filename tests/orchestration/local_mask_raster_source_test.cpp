#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <QBuffer>
#include <QColor>
#include <QColorSpace>
#include <QDataStream>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QImageIOHandler>
#include <QImageReader>
#include <QTemporaryDir>
#include <QThread>
#include <QTransform>

#include <gtest/gtest.h>

#include "catalog_database.h"
#include "catalog_develop_repository.h"
#include "catalog_orchestrator.h"
#include "compute_permit_pool.h"
#include "editor_orchestrator.h"
#include "export_pipeline.h"
#include "preview_orchestrator.h"
#include "preview_pipeline.h"
#include "test_application.h"
#include "test_path_identity_service.h"

namespace flexraw::core::orchestration
{
namespace
{

// 목적: public owner delivery를 bounded하게 처리
// 입력: 완료 조건
// 출력: 제한 시간 내 완료 여부
bool awaitRasterSource(const std::function<bool()>& ready)
{
    QElapsedTimer timer;
    timer.start();
    while (!ready() && timer.elapsed() < 5000)
    {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        QThread::msleep(1);
    }
    return ready();
}

// 목적: 실제 JPEG decoder가 읽을 EXIF orientation fixture 작성
// 입력: encoded pixel image, output 경로와 TIFF orientation
// 출력: 압축 image를 보존하고 APP1 orientation을 추가한 파일의 쓰기 성공 여부
bool writeRasterOrientationFixture(const QImage& image, const QString& path, std::uint16_t orientation)
{
    QBuffer encoded;
    if (!encoded.open(QIODevice::WriteOnly) || !image.save(&encoded, "JPEG", 100))
    {
        return false;
    }
    QByteArray exif("Exif\0\0", 6);
    QDataStream tiff(&exif, QIODevice::Append);
    tiff.setByteOrder(QDataStream::LittleEndian);
    tiff.writeRawData("II", 2);
    tiff << quint16(42) << quint32(8) << quint16(1) << quint16(0x0112) << quint16(3) << quint32(1)
         << quint16(orientation) << quint16(0) << quint32(0);
    QByteArray segment;
    QDataStream marker(&segment, QIODevice::WriteOnly);
    marker.setByteOrder(QDataStream::BigEndian);
    marker << quint16(0xffe1) << quint16(exif.size() + 2);
    segment += exif;
    QFile output(path);
    if (!output.open(QIODevice::WriteOnly))
    {
        return false;
    }
    const auto bytes = encoded.data();
    const auto result = bytes.first(2) + segment + bytes.sliced(2);
    return bytes.startsWith(QByteArray::fromHex("ffd8")) && output.write(result) == result.size();
}

// 목적: QImage storage format과 구분하여 같은 grid의 logical RGBA pixel을 엄격 비교
// 입력: actual/expected raster와 XML diagnostic prefix
// 출력: 크기·색공간·pixel mismatch assertion과 수치 property
void expectLogicalRasterIdentity(const QImage& actual, const QImage& expected, const std::string& phase)
{
    ASSERT_EQ(actual.size(), expected.size());
    EXPECT_EQ(actual.colorSpace(), expected.colorSpace());
    const auto a = actual.convertToFormat(QImage::Format_RGBA8888);
    const auto b = expected.convertToFormat(QImage::Format_RGBA8888);
    int mismatch = 0;
    int maximumDifference = 0;
    for (int y = 0; y < a.height(); ++y)
        for (int x = 0; x < a.width(); ++x)
        {
            bool differs = false;
            for (int channel = 0; channel < 4; ++channel)
            {
                const auto difference =
                    std::abs(int(a.constScanLine(y)[x * 4 + channel]) - int(b.constScanLine(y)[x * 4 + channel]));
                maximumDifference = std::max(maximumDifference, difference);
                differs = differs || difference != 0;
            }
            mismatch += differs;
        }
    ::testing::Test::RecordProperty(phase + "_mismatched_pixels", mismatch);
    ::testing::Test::RecordProperty(phase + "_max_code_difference", maximumDifference);
    ::testing::Test::RecordProperty(phase + "_storage_format", static_cast<int>(actual.format()));
    ::testing::Test::RecordProperty(phase + "_reference_storage_format", static_cast<int>(expected.format()));
    EXPECT_EQ(mismatch, 0) << phase;
}

struct RasterSourceObservation
{
    PreviewRequest request;
    PreviewTier tier;
};

struct RasterSourceControl
{
    std::atomic_bool holdTool{false};
    std::atomic_bool omitToolProof{false};
    std::atomic_bool omitToolBinding{false};
    std::atomic<std::uint8_t> toolOrientation{0};
    mutable std::mutex mutex;
    std::vector<RasterSourceObservation> observations;

    // 목적: worker thread와 test owner 사이의 실제 요청 관측값 복사
    // 입력: 없음
    // 출력: 동기화된 request/tier 목록
    std::vector<RasterSourceObservation> snapshot() const
    {
        const std::lock_guard lock(mutex);
        return observations;
    }
};

class ObservedRasterPipeline final : public IPreviewPipeline
{
public:
    // 목적: 실제 file pipeline에 test-owned observation과 gate만 연결
    // 입력: cache 경로, compute pool과 관측 state
    // 출력: 실제 decoder/processing을 유지하는 test pipeline
    ObservedRasterPipeline(const QString& cache,
                           ComputePermitPool& permits,
                           std::shared_ptr<RasterSourceControl> control)
        : m_pipeline(cache, permits), m_control(std::move(control))
    {}

    // 목적: 실제 request를 기록한 뒤 public pipeline 호출
    // 입력: immutable request/tier와 cancellation token
    // 출력: 실제 frame 또는 test가 요청한 누락 proof
    PreviewPipelineResult render(const PreviewRequest& request,
                                 PreviewTier tier,
                                 const types::CancellationToken& cancellation) override
    {
        {
            const std::lock_guard lock(m_control->mutex);
            m_control->observations.push_back({request, tier});
        }
        QElapsedTimer timer;
        timer.start();
        while (request.role == client::PreviewFrameRole::EditableTool && m_control->holdTool &&
               !cancellation.isCancellationRequested() && timer.elapsed() < 5000)
        {
            QThread::msleep(1);
        }
        auto result = m_pipeline.render(request, tier, cancellation);
        if (result.hasValue() && request.role == client::PreviewFrameRole::EditableTool)
        {
            if (m_control->omitToolProof)
            {
                result.value().editableSourceGeometry.reset();
                result.value().samplingGeometry.reset();
            }
            if (m_control->omitToolBinding)
            {
                result.value().sourceBinding.reset();
            }
            const auto orientation = m_control->toolOrientation.load();
            if (orientation != 0 && result.value().samplingGeometry)
            {
                result.value().samplingGeometry->sourceOrientation = orientation;
                if (result.value().editableSourceGeometry)
                    result.value().editableSourceGeometry->sourceOrientation = orientation;
            }
        }
        return result;
    }

private:
    FilePreviewPipeline m_pipeline;
    std::shared_ptr<RasterSourceControl> m_control;
};

class LocalMaskRasterSourceTest : public ::testing::Test
{
protected:
    // 목적: mask 없는 실제 bound PNG와 processing opt-in owner 조립
    // 입력: 없음
    // 출력: non-full crop/CW90 recipe를 선택한 Editor
    void SetUp() override
    {
        (void)test::application();
        ASSERT_TRUE(directory.isValid());
        sourcePath = directory.filePath(QStringLiteral("empty.png"));
        QImage image(101, 73, QImage::Format_RGBA8888);
        image.setColorSpace(QColorSpace(QColorSpace::SRgb));
        for (int y = 0; y < image.height(); ++y)
            for (int x = 0; x < image.width(); ++x)
                image.setPixelColor(x, y, QColor((x * 3 + y) % 256, (x + y * 2) % 256, (x * 2 + y * 3) % 256));
        ASSERT_TRUE(image.save(sourcePath, "PNG"));
        descriptor = {
            sourcePath, QStringLiteral("png"), QStringLiteral("empty.png"), types::SupportedFileKind::RasterImage};
        catalogPath = directory.filePath(QStringLiteral("catalog.db"));
        ASSERT_TRUE(catalog.openCatalog(catalogPath).hasValue());
        const auto registered = catalog.registerPhoto({descriptor, types::FileScanStatus::Ready});
        ASSERT_TRUE(registered.hasValue());
        photoId = registered.value();
        ASSERT_TRUE(awaitRasterSource([&] {
            const auto photo = catalog.resolvePhoto(photoId);
            return photo.hasValue() && types::hasSourceContentHash(photo.value().photo.fingerprint);
        }));
        params.crop = {0.1, 0.2, 0.8, 0.9};
        params.rightAngleRotation = types::RightAngleRotation::Clockwise90;
        {
            const auto opened = catalog::CatalogDatabase::open(catalogPath);
            ASSERT_TRUE(opened.hasValue());
            ASSERT_TRUE(catalog::CatalogDevelopRepository(*opened.value())
                            .saveRecipeState(photoId, {params, {}}, 0)
                            .hasValue());
        }
        QObject::connect(
            &editor, &EditorOrchestrator::previewUpdated, &observer, [&](const auto& frame) { normal = frame; });
        QObject::connect(&editor, &EditorOrchestrator::previewEditableSourceUpdated, &observer, [&](const auto& frame) {
            tool = frame;
        });
        QObject::connect(
            &editor, &EditorOrchestrator::previewDetailUpdated, &observer, [&](const auto& frame) { detail = frame; });
        QObject::connect(&editor, &EditorOrchestrator::previewCapturedTerminal, &observer, [&](const auto& terminal) {
            terminals.push_back(terminal);
        });
        ASSERT_TRUE(editor.selectCatalogPhoto(photoId, {64, 48}).hasValue());
        ASSERT_TRUE(awaitRasterSource(
            [&] { return normal && !editor.activePreviewContext(client::PreviewFrameRole::Normal); }));
    }

    // 목적: independent consumer의 첫 source가 terminal까지 도착하도록 대기
    // 입력: 없음
    // 출력: 실제 frame과 terminal을 받은 경우 true
    bool openTool()
    {
        const auto submitted = editor.setPreviewEditableSource({true});
        return submitted.hasValue() && awaitRasterSource([&] {
                   return tool && !editor.activePreviewContext(client::PreviewFrameRole::EditableTool);
               });
    }

    // 목적: 같은 owner에서 추가 실제 Raster의 empty recipe 선택
    // 입력: 완성된 fixture path와 global recipe
    // 출력: 등록/hash/선택과 초기 Normal frame의 완료 여부
    bool selectAdditionalRaster(const QString& path, const types::DevelopParams& developParams)
    {
        const QFileInfo info(path);
        descriptor = {path, info.suffix(), info.fileName(), types::SupportedFileKind::RasterImage};
        const auto registered = catalog.registerPhoto({descriptor, types::FileScanStatus::Ready});
        if (!registered.hasValue())
            return false;
        photoId = registered.value();
        if (!awaitRasterSource([&] {
                const auto photo = catalog.resolvePhoto(photoId);
                return photo.hasValue() && types::hasSourceContentHash(photo.value().photo.fingerprint);
            }))
            return false;
        const auto opened = catalog::CatalogDatabase::open(catalogPath);
        if (!opened.hasValue() || !catalog::CatalogDevelopRepository(*opened.value())
                                       .saveRecipeState(photoId, {developParams, {}}, 0)
                                       .hasValue())
            return false;
        normal.reset();
        tool.reset();
        detail.reset();
        return editor.selectCatalogPhoto(photoId, {64, 48}).hasValue() && awaitRasterSource([&] {
                   return normal && normal->sourcePath == path &&
                          !editor.activePreviewContext(client::PreviewFrameRole::Normal);
               });
    }

    QTemporaryDir directory;
    CatalogOrchestrator catalog;
    ComputePermitPool permits{1};
    std::shared_ptr<RasterSourceControl> control = std::make_shared<RasterSourceControl>();
    PreviewOrchestrator preview{
        std::make_unique<ObservedRasterPipeline>(directory.filePath(QStringLiteral("cache")), permits, control)};
    EditorOrchestrator editor{preview, catalog, client::EditorPersistenceMode::ExplicitOnly, nullptr, true};
    QString sourcePath;
    QString catalogPath;
    types::FileDescriptor descriptor;
    types::PhotoId photoId;
    types::DevelopParams params;
    std::optional<PreviewResult> normal;
    std::optional<PreviewResult> tool;
    std::optional<PreviewResult> detail;
    std::vector<client::PreviewTerminal> terminals;
    QObject observer;
};

TEST_F(LocalMaskRasterSourceTest, FirstLinearAndRadialStartFromEmptyVerifiedTool)
{
    const auto baseline = editor.editorSnapshot();
    ASSERT_TRUE(baseline.sourceFixedLocalMasks.masks.empty());
    ASSERT_TRUE(openTool());
    ASSERT_EQ(tool->tier, PreviewTier::Standard);
    ASSERT_TRUE(tool->frameProjection);
    ASSERT_TRUE(editor.editorSnapshot().localMaskMutationAvailable);
    for (const auto kind : {client::NewLocalMaskKind::LinearGradient, client::NewLocalMaskKind::RadialGradient})
    {
        const auto snapshot = editor.editorSnapshot();
        ASSERT_TRUE(snapshot.maskProjection);
        const auto started = editor.beginLocalMaskEdit(
            {{snapshot.photoId, snapshot.contentRevision}, snapshot.maskProjection->projectionId, std::nullopt, kind});
        ASSERT_TRUE(started.hasValue());
        ASSERT_TRUE(started.value().localMaskDraft);
        ASSERT_TRUE(editor.cancelLocalMaskEdit(started.value().localMaskDraft->sessionId).hasValue());
    }
    EXPECT_EQ(editor.editorSnapshot().contentRevision, baseline.contentRevision);
    EXPECT_EQ(editor.editorSnapshot().sourceFixedLocalMasks, baseline.sourceFixedLocalMasks);
    EXPECT_EQ(editor.editorSnapshot().canUndo, baseline.canUndo);
}

TEST_F(LocalMaskRasterSourceTest, EmptyToolNativeDetailMatchesFullExportOutsideCommittedCrop)
{
    ASSERT_TRUE(openTool());
    const auto parent = editor.previewExactDetailParent(client::PreviewFrameRole::EditableTool);
    ASSERT_TRUE(parent);
    ASSERT_EQ(parent->projection.canonicalRegion, (types::PixelRect{0, 0, 73, 101}));
    const client::PreviewSourceRegion region{63, 90, 10, 11};
    const auto submitted = editor.setPreviewDetail({true, {}, region, parent});
    ASSERT_TRUE(submitted.hasValue());
    ASSERT_TRUE(
        awaitRasterSource([&] { return detail && !editor.activePreviewContext(client::PreviewFrameRole::Detail); }));
    ASSERT_TRUE(detail->frameProjection);
    EXPECT_EQ(detail->frameProjection->canonicalRegion, (types::PixelRect{63, 90, 10, 11}));
    EXPECT_EQ(detail->exactParent, parent);
    auto fullParams = params;
    fullParams.crop = {};
    ExportFileRequest request{descriptor, directory.filePath(QStringLiteral("full.png")), catalogPath, {}, {}};
    request.options.format = export_::RasterExportFormat::Png;
    request.recipeOverride = types::DevelopRecipe{fullParams, {}};
    FileExportPipeline pipeline(flexraw::test::testPathIdentityService());
    const types::CancellationSource cancellation;
    const auto exported = pipeline.execute(ExportRequest{request}, cancellation.token(), {});
    ASSERT_TRUE(exported.hasValue());
    ASSERT_EQ(exported.value().succeededCount, 1);
    const QImage reference(request.outputPath);
    ASSERT_EQ(reference.size(), QSize(73, 101));
    EXPECT_EQ(detail->image.convertToFormat(QImage::Format_RGBA8888),
              reference.copy(63, 90, 10, 11).convertToFormat(QImage::Format_RGBA8888));
    EXPECT_TRUE(editor.editorSnapshot().sourceFixedLocalMasks.masks.empty());
}

TEST_F(LocalMaskRasterSourceTest, MissingToolGeometryFailsInsteadOfPublishingLegacyPixels)
{
    const auto original = *normal;
    const auto originalMutationAvailable = editor.editorSnapshot().localMaskMutationAvailable;
    control->omitToolProof = true;
    const auto submitted = editor.setPreviewEditableSource({true});
    ASSERT_TRUE(submitted.hasValue());
    ASSERT_TRUE(submitted.value().activeRequestId);
    ASSERT_TRUE(awaitRasterSource([&] {
        return std::any_of(terminals.begin(), terminals.end(), [&](const auto& value) {
            return value.requestId == *submitted.value().activeRequestId &&
                   value.state == client::PreviewTerminalState::Failed;
        });
    }));
    EXPECT_FALSE(tool);
    EXPECT_FALSE(editor.previewExactDetailParent(client::PreviewFrameRole::EditableTool));
    EXPECT_FALSE(editor.previewEditableSourceState().enabled);
    EXPECT_EQ(editor.editorSnapshot().localMaskMutationAvailable, originalMutationAvailable);
    EXPECT_EQ(normal->requestId, original.requestId);
    EXPECT_EQ(normal->image, original.image);
}

TEST_F(LocalMaskRasterSourceTest, MissingToolBindingFailsEvenWhenRecipeIsEmpty)
{
    control->omitToolBinding = true;
    const auto submitted = editor.setPreviewEditableSource({true});
    ASSERT_TRUE(submitted.hasValue());
    ASSERT_TRUE(submitted.value().activeRequestId);
    ASSERT_TRUE(awaitRasterSource([&] {
        return std::any_of(terminals.begin(), terminals.end(), [&](const auto& value) {
            return value.requestId == *submitted.value().activeRequestId &&
                   value.state == client::PreviewTerminalState::Failed;
        });
    }));
    EXPECT_FALSE(tool);
    EXPECT_FALSE(editor.previewExactDetailParent(client::PreviewFrameRole::EditableTool));
    EXPECT_TRUE(editor.editorSnapshot().sourceFixedLocalMasks.masks.empty());
    EXPECT_EQ(std::count_if(terminals.begin(),
                            terminals.end(),
                            [&](const auto& value) { return value.requestId == *submitted.value().activeRequestId; }),
              1);
}

TEST_F(LocalMaskRasterSourceTest, SameVerifiedPendingIsReusedAndDetachKeepsParentReadMode)
{
    control->holdTool = true;
    const auto first = editor.setPreviewEditableSource({true});
    ASSERT_TRUE(first.hasValue() && first.value().activeRequestId);
    ASSERT_TRUE(awaitRasterSource([&] {
        const auto observations = control->snapshot();
        return std::any_of(observations.begin(), observations.end(), [](const auto& value) {
            return value.request.role == client::PreviewFrameRole::EditableTool;
        });
    }));
    for (int i = 0; i < 3; ++i)
    {
        const auto again = editor.setPreviewEditableSource({true});
        ASSERT_TRUE(again.hasValue());
        EXPECT_EQ(again.value().activeRequestId, first.value().activeRequestId);
    }
    ASSERT_TRUE(editor.setPreviewCropEditing({true}).hasValue());
    ASSERT_TRUE(editor.setPreviewEditableSource({false}).hasValue());
    EXPECT_FALSE(editor.previewEditableSourceState().enabled);
    EXPECT_TRUE(editor.previewCropEditingState().enabled);
    control->holdTool = false;
    ASSERT_TRUE(awaitRasterSource(
        [&] { return tool && !editor.activePreviewContext(client::PreviewFrameRole::EditableTool); }));
    const auto parent = editor.previewExactDetailParent(client::PreviewFrameRole::EditableTool);
    ASSERT_TRUE(parent);
    EXPECT_EQ(parent->context.requestId, first.value().activeRequestId);
    const auto child = editor.setPreviewDetail({true, {}, {63, 90, 10, 11}, parent});
    ASSERT_TRUE(child.hasValue());
    ASSERT_TRUE(
        awaitRasterSource([&] { return detail && !editor.activePreviewContext(client::PreviewFrameRole::Detail); }));
    ASSERT_TRUE(detail->frameProjection);
    const auto observations = control->snapshot();
    EXPECT_EQ(
        std::count_if(observations.begin(),
                      observations.end(),
                      [](const auto& value) { return value.request.role == client::PreviewFrameRole::EditableTool; }),
        1);
    const auto request = std::find_if(observations.begin(), observations.end(), [](const auto& value) {
        return value.request.role == client::PreviewFrameRole::Detail;
    });
    ASSERT_NE(request, observations.end());
    EXPECT_TRUE(request->request.requireVerifiedRasterSource);
    EXPECT_TRUE(request->request.localMasks.masks.empty());
}

TEST_F(LocalMaskRasterSourceTest, CompletedLegacyCropIsUpgradedAndOldReplayCannotEraseVerifiedParent)
{
    ASSERT_TRUE(editor.setPreviewCropEditing({true}).hasValue());
    ASSERT_TRUE(awaitRasterSource(
        [&] { return tool && !editor.activePreviewContext(client::PreviewFrameRole::EditableTool); }));
    const auto legacy = *tool;
    EXPECT_EQ(legacy.tier, PreviewTier::Standard);
    EXPECT_TRUE(legacy.frameProjection);
    control->holdTool = true;
    tool.reset();
    const auto upgraded = editor.setPreviewEditableSource({true});
    ASSERT_TRUE(upgraded.hasValue() && upgraded.value().activeRequestId);
    EXPECT_NE(upgraded.value().activeRequestId->value, legacy.requestId);
    EXPECT_TRUE(editor.previewCropEditingState().enabled);
    EXPECT_FALSE(editor.acceptedPreviewContext(client::PreviewFrameRole::EditableTool));
    EXPECT_FALSE(editor.previewExactDetailParent(client::PreviewFrameRole::EditableTool));
    emit preview.previewUpdated(legacy);
    emit preview.previewCompleted(legacy.requestId);
    EXPECT_FALSE(tool);
    control->holdTool = false;
    ASSERT_TRUE(awaitRasterSource(
        [&] { return tool && !editor.activePreviewContext(client::PreviewFrameRole::EditableTool); }));
    const auto parent = editor.previewExactDetailParent(client::PreviewFrameRole::EditableTool);
    ASSERT_TRUE(parent);
    EXPECT_EQ(parent->context.requestId, upgraded.value().activeRequestId);
    const auto count = control->snapshot().size();
    const auto reused = editor.setPreviewEditableSource({true});
    ASSERT_TRUE(reused.hasValue());
    EXPECT_FALSE(reused.value().activeRequestId);
    EXPECT_EQ(control->snapshot().size(), count);
    emit preview.previewUpdated(legacy);
    emit preview.previewCancelled(legacy.requestId);
    emit preview.previewCompleted(legacy.requestId);
    EXPECT_EQ(editor.previewExactDetailParent(client::PreviewFrameRole::EditableTool), parent);
    EXPECT_EQ(
        std::count_if(terminals.begin(),
                      terminals.end(),
                      [&](const auto& value) { return value.requestId == client::PreviewRequestId{legacy.requestId}; }),
        1);
}

TEST_F(LocalMaskRasterSourceTest, PendingLegacyCropUpgradeReusesTheNewVerifiedRequest)
{
    control->holdTool = true;
    const auto crop = editor.setPreviewCropEditing({true});
    ASSERT_TRUE(crop.hasValue() && crop.value().activeRequestId);
    ASSERT_TRUE(awaitRasterSource([&] {
        const auto observations = control->snapshot();
        return std::any_of(observations.begin(), observations.end(), [](const auto& value) {
            return value.request.role == client::PreviewFrameRole::EditableTool;
        });
    }));
    const auto upgraded = editor.setPreviewEditableSource({true});
    ASSERT_TRUE(upgraded.hasValue() && upgraded.value().activeRequestId);
    EXPECT_NE(upgraded.value().activeRequestId, crop.value().activeRequestId);
    ASSERT_TRUE(awaitRasterSource([&] {
        const auto observations = control->snapshot();
        return std::any_of(observations.begin(), observations.end(), [](const auto& value) {
            return value.request.role == client::PreviewFrameRole::EditableTool &&
                   value.request.requireVerifiedRasterSource;
        });
    }));
    const auto again = editor.setPreviewEditableSource({true});
    ASSERT_TRUE(again.hasValue());
    EXPECT_EQ(again.value().activeRequestId, upgraded.value().activeRequestId);
    control->holdTool = false;
    ASSERT_TRUE(awaitRasterSource(
        [&] { return tool && !editor.activePreviewContext(client::PreviewFrameRole::EditableTool); }));
    EXPECT_EQ(tool->requestId, upgraded.value().activeRequestId->value);
    ASSERT_TRUE(tool->frameProjection);
    EXPECT_TRUE(editor.previewCropEditingState().enabled);
    EXPECT_EQ(std::count_if(terminals.begin(),
                            terminals.end(),
                            [&](const auto& value) {
                                return value.requestId == *crop.value().activeRequestId &&
                                       value.state == client::PreviewTerminalState::Cancelled;
                            }),
              1);
}

TEST_F(LocalMaskRasterSourceTest, EmptyVerifiedRequestsValidateAdmissionAndPreserveDiskCacheProof)
{
    ASSERT_TRUE(openTool());
    const auto observations = control->snapshot();
    const auto observed = std::find_if(observations.begin(), observations.end(), [](const auto& value) {
        return value.request.role == client::PreviewFrameRole::EditableTool;
    });
    ASSERT_NE(observed, observations.end());
    const auto request = observed->request;
    ASSERT_TRUE(request.requireVerifiedRasterSource);
    ASSERT_TRUE(request.localMasks.masks.empty());
    const types::CancellationSource cancellation;
    const auto cache = directory.filePath(QStringLiteral("fresh-cache"));
    FilePreviewPipeline first(cache, permits);
    const auto initial = first.render(request, PreviewTier::Standard, cancellation.token());
    ASSERT_TRUE(initial.hasValue());
    FilePreviewPipeline reopened(cache, permits);
    const auto cached = reopened.render(request, PreviewTier::Standard, cancellation.token());
    ASSERT_TRUE(cached.hasValue());
    EXPECT_TRUE(cached.value().stats.sourceCacheHit);
    EXPECT_EQ(cached.value().image, initial.value().image);
    EXPECT_EQ(cached.value().sourceBinding, initial.value().sourceBinding);
    EXPECT_EQ(cached.value().samplingGeometry, initial.value().samplingGeometry);
    auto invalid = request;
    invalid.sourceReadContext.reset();
    const auto unbound = reopened.render(invalid, PreviewTier::Standard, cancellation.token());
    ASSERT_TRUE(unbound.hasError());
    EXPECT_EQ(unbound.error().code, types::ErrorCode::Conflict);
    const auto thumbnail = reopened.render(request, PreviewTier::Thumbnail, cancellation.token());
    ASSERT_TRUE(thumbnail.hasError());
    EXPECT_EQ(thumbnail.error().code, types::ErrorCode::UnsupportedFormat);
    invalid = request;
    invalid.source.kind = types::SupportedFileKind::Raw;
    const auto wrongKind = reopened.render(invalid, PreviewTier::Standard, cancellation.token());
    ASSERT_TRUE(wrongKind.hasError());
    EXPECT_EQ(wrongKind.error().code, types::ErrorCode::InvalidArgument);
}

TEST_F(LocalMaskRasterSourceTest, CommitAndUndoPreserveGlobalRecipeAndOneAggregateHistoryStep)
{
    ASSERT_TRUE(openTool());
    const auto baseline = editor.editorSnapshot();
    ASSERT_TRUE(baseline.maskProjection);
    const auto started = editor.beginLocalMaskEdit({{baseline.photoId, baseline.contentRevision},
                                                    baseline.maskProjection->projectionId,
                                                    std::nullopt,
                                                    client::NewLocalMaskKind::RadialGradient});
    ASSERT_TRUE(started.hasValue() && started.value().localMaskDraft);
    const auto draft = *started.value().localMaskDraft;
    const auto changed =
        editor.updateLocalMaskDraft({draft.sessionId, draft.draftRevision, draft.projectionId, std::nullopt, 0.3F});
    ASSERT_TRUE(changed.hasValue() && changed.value().localMaskDraft);
    EXPECT_EQ(changed.value().contentRevision, baseline.contentRevision);
    const auto latest = *changed.value().localMaskDraft;
    const auto committed = editor.commitLocalMaskEdit(
        {latest.sessionId, latest.baseContentRevision, latest.draftRevision, latest.projectionId});
    ASSERT_TRUE(committed.hasValue());
    ASSERT_EQ(committed.value().sourceFixedLocalMasks.masks.size(), 1U);
    EXPECT_EQ(committed.value().params, baseline.params);
    EXPECT_EQ(committed.value().contentRevision.develop, baseline.contentRevision.develop);
    ASSERT_TRUE(committed.value().sourceFixedLocalMasks.sourceBasis);
    EXPECT_EQ(committed.value().sourceFixedLocalMasks.sourceBasis->width, 101U);
    EXPECT_EQ(committed.value().sourceFixedLocalMasks.sourceBasis->height, 73U);
    const auto undone = editor.undoEditor({committed.value().photoId, committed.value().contentRevision});
    ASSERT_TRUE(undone.hasValue());
    EXPECT_TRUE(undone.value().sourceFixedLocalMasks.masks.empty());
    EXPECT_EQ(undone.value().params, baseline.params);
    EXPECT_FALSE(undone.value().canUndo);
    const auto redone = editor.redoEditor({undone.value().photoId, undone.value().contentRevision});
    ASSERT_TRUE(redone.hasValue());
    EXPECT_EQ(redone.value().sourceFixedLocalMasks, committed.value().sourceFixedLocalMasks);
    EXPECT_EQ(redone.value().params, baseline.params);
}

TEST_F(LocalMaskRasterSourceTest, CancelAfterAcceptedDraftRestoresEmptyVerifiedToolAtTheSameProjection)
{
    ASSERT_TRUE(openTool());
    const auto baseline = editor.editorSnapshot();
    ASSERT_TRUE(baseline.maskProjection);
    const auto started = editor.beginLocalMaskEdit({{baseline.photoId, baseline.contentRevision},
                                                    baseline.maskProjection->projectionId,
                                                    std::nullopt,
                                                    client::NewLocalMaskKind::LinearGradient});
    ASSERT_TRUE(started.hasValue() && started.value().localMaskDraft);
    const auto draft = *started.value().localMaskDraft;
    const auto changed =
        editor.updateLocalMaskDraft({draft.sessionId, draft.draftRevision, draft.projectionId, std::nullopt, 0.3F});
    ASSERT_TRUE(changed.hasValue() && changed.value().localMaskDraft);
    ASSERT_TRUE(awaitRasterSource([&] {
        const auto parent = editor.previewExactDetailParent(client::PreviewFrameRole::EditableTool);
        return parent && parent->context.draftIdentity && parent->context.draftIdentity->sessionId == draft.sessionId;
    }));
    const auto old = *editor.previewExactDetailParent(client::PreviewFrameRole::EditableTool);
    ASSERT_TRUE(editor.cancelLocalMaskEdit(draft.sessionId).hasValue());
    ASSERT_TRUE(awaitRasterSource([&] {
        const auto parent = editor.previewExactDetailParent(client::PreviewFrameRole::EditableTool);
        return parent && !parent->context.draftIdentity && parent->context.requestId != old.context.requestId;
    }));
    const auto restored = editor.previewExactDetailParent(client::PreviewFrameRole::EditableTool);
    ASSERT_TRUE(restored);
    EXPECT_EQ(restored->projection.projectionId, old.projection.projectionId);
    EXPECT_EQ(editor.editorSnapshot().contentRevision, baseline.contentRevision);
    EXPECT_TRUE(editor.editorSnapshot().sourceFixedLocalMasks.masks.empty());
    EXPECT_FALSE(editor.editorSnapshot().canUndo);
}

TEST_F(LocalMaskRasterSourceTest, OrientedJpegToolUsesDecodedBasisAndNativeCanonicalPixels)
{
    const QImage encoded(sourcePath);
    const auto path = directory.filePath(QStringLiteral("oriented.jpg"));
    ASSERT_TRUE(writeRasterOrientationFixture(encoded, path, 6));
    QImageReader reader(path);
    ASSERT_EQ(reader.transformation(), QImageIOHandler::TransformationRotate90);
    reader.setAutoTransform(true);
    const auto decoded = reader.read();
    ASSERT_EQ(decoded.size(), QSize(73, 101));
    auto global = params;
    global.crop = {};
    ASSERT_TRUE(selectAdditionalRaster(path, global));
    ASSERT_TRUE(normal->sourceSize);
    EXPECT_EQ(*normal->sourceSize, QSize(101, 73));
    ASSERT_EQ(normal->tier, PreviewTier::Standard);
    ASSERT_TRUE(openTool());
    const auto snapshot = editor.editorSnapshot();
    ASSERT_TRUE(snapshot.maskProjection);
    EXPECT_EQ(snapshot.maskProjection->sourceBasis.orientation, 6U);
    EXPECT_EQ(snapshot.maskProjection->sourceBasis.width, 73U);
    EXPECT_EQ(snapshot.maskProjection->sourceBasis.height, 101U);
    EXPECT_EQ(snapshot.maskProjection->canonicalFullGeometry, (types::PixelSize{101, 73}));
    const auto parent = editor.previewExactDetailParent(client::PreviewFrameRole::EditableTool);
    ASSERT_TRUE(parent);
    ASSERT_TRUE(editor.setPreviewDetail({true, {}, {91, 62, 10, 11}, parent}).hasValue());
    ASSERT_TRUE(
        awaitRasterSource([&] { return detail && !editor.activePreviewContext(client::PreviewFrameRole::Detail); }));
    ASSERT_TRUE(detail->frameProjection);
    const auto expected = decoded.transformed(QTransform().rotate(90)).copy(91, 62, 10, 11);
    EXPECT_EQ(detail->image.convertToFormat(QImage::Format_RGBA8888),
              expected.convertToFormat(QImage::Format_RGBA8888));
    EXPECT_EQ(detail->frameProjection->canonicalRegion, (types::PixelRect{91, 62, 10, 11}));
}

TEST_F(LocalMaskRasterSourceTest, EveryExifDirectionKeepsNormalAndToolOnOneCanonicalBasis)
{
    auto global = params;
    global.crop = {};
    for (std::uint16_t orientation = 1; orientation <= 8; ++orientation)
    {
        SCOPED_TRACE(orientation);
        const auto path = directory.filePath(QStringLiteral("orientation-%1.jpg").arg(orientation));
        ASSERT_TRUE(writeRasterOrientationFixture(QImage(sourcePath), path, orientation));
        ASSERT_TRUE(selectAdditionalRaster(path, global));
        ASSERT_EQ(normal->tier, PreviewTier::Standard);
        const auto normalParent = editor.previewExactDetailParent(client::PreviewFrameRole::Normal);
        ASSERT_TRUE(normalParent);
        ASSERT_TRUE(openTool());
        const auto toolParent = editor.previewExactDetailParent(client::PreviewFrameRole::EditableTool);
        ASSERT_TRUE(toolParent);
        EXPECT_EQ(normalParent->projection.canonicalFullGeometry, toolParent->projection.canonicalFullGeometry);
        EXPECT_EQ(normalParent->projection.canonicalRegion, toolParent->projection.canonicalRegion);
        EXPECT_EQ(normalParent->projection.projectionId, toolParent->projection.projectionId);
        expectLogicalRasterIdentity(normal->image, tool->image, "normal_tool");
        EXPECT_EQ(editor.editorSnapshot().maskProjection->sourceBasis.orientation, orientation);
    }
}

TEST_F(LocalMaskRasterSourceTest, ProfiledRasterZeroDisabledAndEmptyToolKeepOneWorkingGrid)
{
    QImage tagged(101, 73, QImage::Format_RGBA8888);
    tagged.fill(QColor(180, 70, 125));
    tagged.setColorSpace(QColorSpace(QColorSpace::AdobeRgb));
    const auto path = directory.filePath(QStringLiteral("profiled.png"));
    ASSERT_TRUE(tagged.save(path, "PNG"));
    auto global = params;
    global.crop = {};
    ASSERT_TRUE(selectAdditionalRaster(path, global));
    ASSERT_TRUE(openTool());
    const auto original = tool->image;
    EXPECT_EQ(original.colorSpace(), QColorSpace(QColorSpace::SRgb));
    const auto baseline = editor.editorSnapshot();
    ASSERT_TRUE(baseline.maskProjection);
    const auto started = editor.beginLocalMaskEdit({{baseline.photoId, baseline.contentRevision},
                                                    baseline.maskProjection->projectionId,
                                                    std::nullopt,
                                                    client::NewLocalMaskKind::LinearGradient});
    ASSERT_TRUE(started.hasValue() && started.value().localMaskDraft);
    const auto draft = *started.value().localMaskDraft;
    const auto changed = editor.updateLocalMaskDraft({draft.sessionId,
                                                      draft.draftRevision,
                                                      draft.projectionId,
                                                      types::LinearGradientMask{{0.1, 0.2}, {0.8, 0.7}, false},
                                                      std::nullopt});
    ASSERT_TRUE(changed.hasValue() && changed.value().localMaskDraft);
    ASSERT_TRUE(awaitRasterSource([&] {
        const auto parent = editor.previewExactDetailParent(client::PreviewFrameRole::EditableTool);
        return parent && parent->context.draftIdentity && parent->context.draftIdentity->sessionId == draft.sessionId;
    }));
    expectLogicalRasterIdentity(tool->image, original, "zero");
    const auto latest = *changed.value().localMaskDraft;
    const auto committed = editor.commitLocalMaskEdit(
        {latest.sessionId, latest.baseContentRevision, latest.draftRevision, latest.projectionId});
    ASSERT_TRUE(committed.hasValue());
    ASSERT_EQ(committed.value().sourceFixedLocalMasks.masks.size(), 1U);
    const auto disabled = editor.setLocalMaskEnabled({{committed.value().photoId, committed.value().contentRevision},
                                                      committed.value().sourceFixedLocalMasks.masks[0].id,
                                                      false});
    ASSERT_TRUE(disabled.hasValue());
    ASSERT_TRUE(awaitRasterSource([&] {
        const auto parent = editor.previewExactDetailParent(client::PreviewFrameRole::EditableTool);
        return parent && parent->context.contentRevision == disabled.value().contentRevision &&
               !parent->context.draftIdentity;
    }));
    expectLogicalRasterIdentity(tool->image, original, "disabled");
    const auto removed = editor.removeLocalMask({{disabled.value().photoId, disabled.value().contentRevision},
                                                 disabled.value().sourceFixedLocalMasks.masks[0].id});
    ASSERT_TRUE(removed.hasValue());
    ASSERT_TRUE(awaitRasterSource([&] {
        const auto parent = editor.previewExactDetailParent(client::PreviewFrameRole::EditableTool);
        return parent && parent->context.contentRevision == removed.value().contentRevision &&
               !parent->context.draftIdentity;
    }));
    expectLogicalRasterIdentity(tool->image, original, "empty");
    EXPECT_EQ(editor.editorSnapshot().params, baseline.params);
}

TEST_F(LocalMaskRasterSourceTest, InvalidMirroredSourceProofDoesNotBecomeLegacyToolSuccess)
{
    const auto path = directory.filePath(QStringLiteral("mirrored.jpg"));
    ASSERT_TRUE(writeRasterOrientationFixture(QImage(sourcePath), path, 2));
    QImageReader reader(path);
    ASSERT_EQ(reader.transformation(), QImageIOHandler::TransformationMirror);
    ASSERT_TRUE(selectAdditionalRaster(path, params));
    control->toolOrientation = 9;
    const auto submitted = editor.setPreviewEditableSource({true});
    ASSERT_TRUE(submitted.hasValue() && submitted.value().activeRequestId);
    ASSERT_TRUE(awaitRasterSource([&] {
        return std::any_of(terminals.begin(), terminals.end(), [&](const auto& value) {
            return value.requestId == *submitted.value().activeRequestId &&
                   value.state == client::PreviewTerminalState::Failed;
        });
    }));
    EXPECT_FALSE(tool);
    EXPECT_FALSE(editor.previewExactDetailParent(client::PreviewFrameRole::EditableTool));
    EXPECT_TRUE(editor.editorSnapshot().sourceFixedLocalMasks.masks.empty());
}

TEST_F(LocalMaskRasterSourceTest, ChangedSourceWhileVerifiedToolIsPendingCannotPublishAFrame)
{
    control->holdTool = true;
    const auto submitted = editor.setPreviewEditableSource({true});
    ASSERT_TRUE(submitted.hasValue() && submitted.value().activeRequestId);
    ASSERT_TRUE(awaitRasterSource([&] {
        const auto observations = control->snapshot();
        return std::any_of(observations.begin(), observations.end(), [](const auto& value) {
            return value.request.role == client::PreviewFrameRole::EditableTool;
        });
    }));
    QImage changed(101, 73, QImage::Format_RGBA8888);
    changed.fill(Qt::blue);
    changed.setColorSpace(QColorSpace(QColorSpace::SRgb));
    ASSERT_TRUE(changed.save(sourcePath, "PNG"));
    control->holdTool = false;
    ASSERT_TRUE(awaitRasterSource([&] {
        return std::any_of(terminals.begin(), terminals.end(), [&](const auto& value) {
            return value.requestId == *submitted.value().activeRequestId &&
                   value.state != client::PreviewTerminalState::Completed;
        });
    }));
    EXPECT_FALSE(tool);
    EXPECT_FALSE(editor.previewExactDetailParent(client::PreviewFrameRole::EditableTool));
    EXPECT_TRUE(editor.editorSnapshot().sourceFixedLocalMasks.masks.empty());
}

TEST_F(LocalMaskRasterSourceTest, ChangedBasisCannotPublishVerifiedPixelsWithoutAnAcceptedProjection)
{
    ASSERT_TRUE(openTool());
    ASSERT_TRUE(editor.editorSnapshot().maskProjection);
    EXPECT_EQ(editor.editorSnapshot().maskProjection->sourceBasis.orientation, 1U);
    control->toolOrientation = 3;
    tool.reset();
    ASSERT_TRUE(editor.setPreviewViewport({{65, 49}}).hasValue());
    ASSERT_TRUE(awaitRasterSource([&] {
        return std::any_of(terminals.begin(), terminals.end(), [](const auto& value) {
            return value.capturedContext && value.capturedContext->role == client::PreviewFrameRole::EditableTool &&
                   value.state == client::PreviewTerminalState::Failed;
        });
    }));
    EXPECT_FALSE(tool);
    EXPECT_FALSE(editor.editorSnapshot().maskProjection);
    EXPECT_FALSE(editor.previewExactDetailParent(client::PreviewFrameRole::EditableTool));
    EXPECT_FALSE(editor.editorSnapshot().localMaskMutationAvailable);
}

}  // namespace
}  // namespace flexraw::core::orchestration
