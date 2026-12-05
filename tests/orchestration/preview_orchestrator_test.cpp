#include <atomic>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QSemaphore>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>

#include <gtest/gtest.h>

#include "compute_permit_pool.h"
#include "export_pipeline.h"
#include "preview_cache.h"
#include "preview_orchestrator.h"
#include "preview_pipeline.h"
#include "test_application.h"
#include "test_path_identity_service.h"

namespace flexraw::core::orchestration
{
namespace
{

// 목적: image plugin 없이 raster preview test용 BMP 파일 생성
// 입력: path: 생성할 BMP 파일 경로
// 출력: 파일 생성 성공 여부
[[nodiscard]] bool createBitmapFile(const QString& path)
{
    const QByteArray bitmap =
        QByteArray::fromHex("424d3e0000000000000036000000"
                            "28000000020000000100000001001800000000000800000000000000000000000000000000000000"
                            "ff0000ff00000000");
    QFile file(path);

    if (!file.open(QIODevice::WriteOnly))
    {
        return false;
    }

    return file.write(bitmap) == bitmap.size();
}

// 목적: 여러 bounded stripe를 사용하는 Preview integration용 BMP 파일 생성
// 입력: path/size — 저장 위치와 image geometry
// 출력: 파일 생성 성공 여부
[[nodiscard]] bool createGradientBitmapFile(const QString& path, const QSize& size)
{
    QImage image(size, QImage::Format_RGBA8888);
    for (int row = 0; row < size.height(); ++row)
    {
        uchar* pixels = image.scanLine(row);
        for (int column = 0; column < size.width(); ++column)
        {
            uchar* pixel = pixels + column * 4;
            pixel[0] = static_cast<uchar>((row * 37 + column * 53 + 7) % 256);
            pixel[1] = static_cast<uchar>((row * 97 + column * 11 + 109) % 256);
            pixel[2] = static_cast<uchar>((row * 13 + column * 83 + 211) % 256);
            pixel[3] = 255;
        }
    }
    return image.save(path, "BMP");
}

// 목적: orchestration contract test용 raster request 생성
// 입력: imagePath: source BMP 경로, revision: develop revision, sequence: editor preview 순서
// 출력: 유효한 PreviewRequest 값
[[nodiscard]] PreviewRequest makeRasterRequest(const QString& imagePath,
                                               types::DevelopRevision revision,
                                               types::PreviewSequence sequence)
{
    return PreviewRequest{
        {{}, imagePath, revision},
        {
            imagePath,
            QStringLiteral("bmp"),
            QStringLiteral("sample.bmp"),
            types::SupportedFileKind::RasterImage,
        },
        QSize{2, 2},
        {},
        sequence,
    };
}

class BlockingPreviewPipeline final : public IPreviewPipeline
{
public:
    // 목적: 첫 render가 test release 전까지 worker thread를 점유하도록 제어
    // 입력: request: 사용하지 않는 request 값, tier: 반환 frame의 tier, cancellationToken: 사용하지 않는 token
    // 출력: 1x1 test frame
    [[nodiscard]] PreviewPipelineResult render(const PreviewRequest&,
                                               PreviewTier,
                                               const types::CancellationToken&) override
    {
        if (m_renderCount.fetch_add(1, std::memory_order_relaxed) == 0)
        {
            firstRenderStarted.release();
            allowFirstRenderToFinish.acquire();
        }

        QImage image(1, 1, QImage::Format_RGBA8888);
        image.fill(Qt::black);
        develop::ImageHistogram histogram;
        histogram.pixelCount = 1;
        develop::ClippingSummary clipping;
        clipping.shadowPixelCount = 1;
        clipping.pixelCount = 1;
        return PreviewPipelineResult::success({image, histogram, clipping, {}});
    }

    QSemaphore firstRenderStarted;
    QSemaphore allowFirstRenderToFinish;

private:
    std::atomic_int m_renderCount{0};
};

class ProgressivePreviewPipeline final : public IPreviewPipeline
{
public:
    // 목적: 요청 tier를 pixel color로 구분하는 deterministic progressive frame 생성
    // 입력: request: 사용하지 않는 request 값, tier: 생성할 progressive 품질 단계, cancellationToken: 미사용
    // 출력: tier별 color를 가진 1x1 test frame
    [[nodiscard]] PreviewPipelineResult render(const PreviewRequest&,
                                               PreviewTier tier,
                                               const types::CancellationToken&) override
    {
        QImage image(1, 1, QImage::Format_RGBA8888);
        image.fill(tier == PreviewTier::Thumbnail ? Qt::red : Qt::green);
        develop::ImageHistogram histogram;
        histogram.pixelCount = 1;
        develop::ClippingSummary clipping;
        clipping.pixelCount = 1;
        return PreviewPipelineResult::success({image, histogram, clipping, {}});
    }
};

class DegradedPreviewPipeline final : public IPreviewPipeline
{
public:
    // 목적: 지정된 progressive tier만 실패시키는 deterministic pipeline 구성
    // 입력: failedTier: 구조화된 오류를 반환할 tier
    // 출력: 다른 tier는 usable frame을 반환하는 test pipeline
    explicit DegradedPreviewPipeline(PreviewTier failedTier) : m_failedTier(failedTier) {}

    // 목적: 한 tier 실패 뒤 남은 tier의 degraded success 의미 검증
    // 입력: request/cancellationToken: 미사용, tier: 성공 또는 실패를 결정할 단계
    // 출력: 지정 tier 오류 또는 tier별 color frame
    [[nodiscard]] PreviewPipelineResult render(const PreviewRequest&,
                                               PreviewTier tier,
                                               const types::CancellationToken&) override
    {
        if (tier == m_failedTier)
        {
            return PreviewPipelineResult::failure(
                {types::ErrorCode::DecodeFailed, QStringLiteral("Intentional degraded preview failure.")});
        }

        QImage image(1, 1, QImage::Format_RGBA8888);
        image.fill(tier == PreviewTier::Thumbnail ? Qt::red : Qt::green);
        develop::ImageHistogram histogram;
        histogram.pixelCount = 1;
        develop::ClippingSummary clipping;
        clipping.pixelCount = 1;
        return PreviewPipelineResult::success({image, histogram, clipping, {}});
    }

private:
    PreviewTier m_failedTier;
};

class PreviewDegradedSuccessTest : public testing::TestWithParam<PreviewTier>
{};

// 목적: parameterized degraded Preview 회귀를 stable CTest 이름으로 표시
// 입력: info: 실패시키는 Preview tier parameter
// 출력: ThumbnailFailure 또는 StandardFailure
[[nodiscard]] std::string degradedPreviewCaseName(const testing::TestParamInfo<PreviewTier>& info)
{
    return info.param == PreviewTier::Thumbnail ? "ThumbnailFailure" : "StandardFailure";
}

struct CancellationProbe
{
    QSemaphore renderStarted;
    QSemaphore cancellationObserved;
    std::atomic_bool timedOut{false};
};

class CancellationAwarePreviewPipeline final : public IPreviewPipeline
{
public:
    // 목적: test와 worker가 공유할 cancellation 관찰 state 저장
    // 입력: probe: render 시작, 취소 관찰과 timeout을 기록할 shared state
    // 출력: cooperative cancellation test pipeline
    explicit CancellationAwarePreviewPipeline(std::shared_ptr<CancellationProbe> probe) : m_probe(std::move(probe)) {}

    // 목적: worker에서 취소 token을 관찰할 때까지 bounded polling 수행
    // 입력: request: 사용하지 않는 request, tier: 사용하지 않는 tier, cancellationToken: 관찰할 token
    // 출력: 취소 관찰 시 Cancelled, 제한 시간 초과 시 Unknown 오류
    [[nodiscard]] PreviewPipelineResult render(const PreviewRequest&,
                                               PreviewTier,
                                               const types::CancellationToken& cancellationToken) override
    {
        m_probe->renderStarted.release();

        for (int attempt = 0; attempt < 5000; ++attempt)
        {
            if (cancellationToken.isCancellationRequested())
            {
                m_probe->cancellationObserved.release();
                return PreviewPipelineResult::failure(
                    {types::ErrorCode::Cancelled, QStringLiteral("Cancellation observed by test pipeline.")});
            }

            QThread::msleep(1);
        }

        m_probe->timedOut.store(true, std::memory_order_release);
        return PreviewPipelineResult::failure(
            {types::ErrorCode::Unknown, QStringLiteral("Timed out waiting for cancellation.")});
    }

private:
    std::shared_ptr<CancellationProbe> m_probe;
};

TEST(PreviewPipelineTest, MatchesLocalPngExportForHslAndCropRecipe)
{
    (void)test::application();
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const QSize size{37, 29};
    const QString sourcePath = QDir(directory.path()).filePath(QStringLiteral("hsl.bmp"));
    ASSERT_TRUE(createGradientBitmapFile(sourcePath, size));
    ComputePermitPool permits(1);
    FilePreviewPipeline preview(QDir(directory.path()).filePath(QStringLiteral("cache")), permits);
    auto request = makeRasterRequest(sourcePath, 1, 1);
    request.targetSize = size;
    request.renderMode = PreviewRenderMode::Final;
    request.params.hsl.channels[0] = {0.4F, -0.3F, 0.2F};
    request.params.hsl.channels[3] = {-0.5F, 0.2F, -0.1F};
    request.params.hsl.channels[7] = {0.2F, -0.1F, 0.3F};
    request.params.crop = {0.2, 0.2, 0.8, 0.8};
    const types::CancellationSource cancellation;
    const auto frame = preview.render(request, PreviewTier::Thumbnail, cancellation.token());
    ASSERT_TRUE(frame.hasValue());
    ASSERT_EQ(frame.value().image.size(), QSize(23, 19));
    ASSERT_TRUE(frame.value().sourceSize.has_value());
    EXPECT_EQ(QSize(23, 19), *frame.value().sourceSize);

    ExportFileRequest exportRequest;
    exportRequest.source = request.source;
    exportRequest.outputPath = QDir(directory.path()).filePath(QStringLiteral("hsl.png"));
    exportRequest.developParams = request.params;
    exportRequest.options.format = export_::RasterExportFormat::Png;
    exportRequest.options.includeMetadata = false;
    FileExportPipeline pipeline(::flexraw::test::testPathIdentityService());
    const auto prepared = pipeline.prepare(exportRequest, cancellation.token());
    ASSERT_TRUE(prepared.hasValue());
    ASSERT_EQ(prepared.value().items.size(), 1);
    const auto exported = pipeline.executeItem(prepared.value().items.front(), cancellation.token());
    ASSERT_TRUE(exported.succeeded) << exported.error.message.toStdString();
    const QImage output(exportRequest.outputPath);
    ASSERT_FALSE(output.isNull());
    const auto actual = output.convertToFormat(QImage::Format_RGBA8888);
    const auto expected = frame.value().image.convertToFormat(QImage::Format_RGBA8888);
    ASSERT_EQ(actual.size(), expected.size());
    for (int row = 0; row < expected.height(); ++row)
    {
        for (int column = 0; column < expected.width(); ++column)
        {
            EXPECT_EQ(actual.pixel(column, row), expected.pixel(column, row)) << column << "," << row;
        }
    }
}

TEST(PreviewPipelineTest, StopsBeforeFilesystemAccessWhenAlreadyCancelled)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    ComputePermitPool computePermitPool(1);
    FilePreviewPipeline pipeline(QDir(directory.path()).filePath(QStringLiteral("cache")), computePermitPool);
    types::CancellationSource cancellationSource;
    cancellationSource.requestCancellation();
    const PreviewRequest request = makeRasterRequest(QStringLiteral("C:/missing/cancelled.bmp"), 0, 0);

    const PreviewPipelineResult result = pipeline.render(request, PreviewTier::Thumbnail, cancellationSource.token());

    ASSERT_TRUE(result.hasError());
    EXPECT_EQ(types::ErrorCode::Cancelled, result.error().code);
}

TEST(PreviewPipelineTest, ReportsFullSourceGeometryAfterRotationAndCrop)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const QSize sourceSize{37, 29};
    const QString imagePath = QDir(directory.path()).filePath(QStringLiteral("source-geometry.bmp"));
    ASSERT_TRUE(createGradientBitmapFile(imagePath, sourceSize));
    ComputePermitPool computePermitPool(1);
    FilePreviewPipeline pipeline(QDir(directory.path()).filePath(QStringLiteral("cache")), computePermitPool);
    PreviewRequest request = makeRasterRequest(imagePath, 1, 1);
    request.targetSize = QSize{5, 5};
    request.params.rightAngleRotation = types::RightAngleRotation::Clockwise90;
    request.params.crop = {0.2, 0.2, 0.8, 0.8};
    const types::CancellationSource cancellationSource;

    const PreviewPipelineResult result = pipeline.render(request, PreviewTier::Thumbnail, cancellationSource.token());

    ASSERT_TRUE(result.hasValue());
    ASSERT_TRUE(result.value().sourceSize.has_value());
    EXPECT_EQ(QSize(19, 23), *result.value().sourceSize);
    EXPECT_LT(result.value().image.width(), result.value().sourceSize->width());
    EXPECT_LT(result.value().image.height(), result.value().sourceSize->height());
}

TEST(PreviewPipelineTest, RendersExactBoundedDetailMatchingFullDevelopWithRotationCropAndHalo)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const QSize sourceSize{73, 61};
    const QString imagePath = QDir(directory.path()).filePath(QStringLiteral("detail-source.bmp"));
    ASSERT_TRUE(createGradientBitmapFile(imagePath, sourceSize));
    ComputePermitPool computePermitPool(2);
    FilePreviewPipeline pipeline(QDir(directory.path()).filePath(QStringLiteral("cache")), computePermitPool);
    PreviewRequest fullRequest = makeRasterRequest(imagePath, 1, 1);
    fullRequest.targetSize = sourceSize;
    fullRequest.params.rightAngleRotation = types::RightAngleRotation::Clockwise90;
    fullRequest.params.crop = {0.1, 0.15, 0.9, 0.85};
    fullRequest.params.luminanceNoiseReduction = 0.4F;
    fullRequest.params.clarity = 0.3F;
    fullRequest.params.sharpeningAmount = 0.25F;
    fullRequest.params.sharpeningRadius = 2.0F;
    const types::CancellationSource cancellationSource;

    const PreviewPipelineResult full = pipeline.render(fullRequest, PreviewTier::Thumbnail, cancellationSource.token());
    ASSERT_TRUE(full.hasValue());
    const PreviewDetailRegion region{5, 7, 17, 19};
    ASSERT_GE(full.value().image.width(), static_cast<int>(region.x + region.width));
    ASSERT_GE(full.value().image.height(), static_cast<int>(region.y + region.height));

    PreviewRequest detailRequest = fullRequest;
    detailRequest.targetSize = QSize{static_cast<int>(region.width), static_cast<int>(region.height)};
    detailRequest.detailRegion = PreviewDetailRegion{region.x, region.y, region.width, region.height};
    const PreviewPipelineResult detail =
        pipeline.render(detailRequest, PreviewTier::Standard, cancellationSource.token());

    ASSERT_TRUE(detail.hasValue());
    ASSERT_EQ(QSize(static_cast<int>(region.width), static_cast<int>(region.height)), detail.value().image.size());
    EXPECT_EQ(0U, detail.value().histogram.pixelCount);
    EXPECT_EQ(0U, detail.value().clipping.pixelCount);
    const QImage expected = full.value().image.copy(static_cast<int>(region.x),
                                                    static_cast<int>(region.y),
                                                    static_cast<int>(region.width),
                                                    static_cast<int>(region.height));
    const QImage actual = detail.value().image.convertToFormat(QImage::Format_RGBA8888);
    ASSERT_EQ(expected.size(), actual.size());
    for (int row = 0; row < expected.height(); ++row)
    {
        for (int column = 0; column < expected.width(); ++column)
        {
            EXPECT_EQ(expected.pixel(column, row), actual.pixel(column, row)) << column << "," << row;
        }
    }
}

TEST(PreviewPipelineTest, DownscalesInteractiveFrameAndSkipsAnalysis)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const QString imagePath = QDir(directory.path()).filePath(QStringLiteral("interactive.bmp"));
    ASSERT_TRUE(createBitmapFile(imagePath));
    ComputePermitPool computePermitPool(1);
    FilePreviewPipeline pipeline(QDir(directory.path()).filePath(QStringLiteral("cache")), computePermitPool);
    PreviewRequest request = makeRasterRequest(imagePath, 1, 1);
    request.renderMode = PreviewRenderMode::Interactive;
    const types::CancellationSource cancellationSource;

    const PreviewPipelineResult result = pipeline.render(request, PreviewTier::Thumbnail, cancellationSource.token());

    ASSERT_TRUE(result.hasValue());
    EXPECT_EQ(result.value().image.size(), QSize(1, 1));
    EXPECT_EQ(result.value().histogram.pixelCount, 0U);
    EXPECT_EQ(result.value().clipping.pixelCount, 0U);
    EXPECT_TRUE(result.value().hardClippingMap.isEmpty());
    EXPECT_EQ(result.value().stats.analysisMs, 0);
    EXPECT_EQ(computePermitPool.snapshot().permitHighWater, 1);
}

TEST(PreviewPipelineTest, UsesBoundedComputePermitsForFloat32SpatialChain)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const QSize imageSize{17, 513};
    const QString imagePath = QDir(directory.path()).filePath(QStringLiteral("bounded.bmp"));
    ASSERT_TRUE(createGradientBitmapFile(imagePath, imageSize));
    ComputePermitPool computePermitPool(4);
    FilePreviewPipeline pipeline(QDir(directory.path()).filePath(QStringLiteral("cache")), computePermitPool);
    PreviewRequest request = makeRasterRequest(imagePath, 1, 1);
    request.targetSize = imageSize;
    request.renderMode = PreviewRenderMode::Final;
    request.params.luminanceNoiseReduction = 0.7F;
    request.params.colorNoiseReduction = 0.6F;
    request.params.clarity = 0.8F;
    request.params.sharpeningAmount = 0.65F;
    request.params.sharpeningRadius = 3.0F;
    request.params.sharpeningDetail = 0.35F;
    request.params.sharpeningMasking = 0.4F;
    const types::CancellationSource cancellationSource;

    const PreviewPipelineResult result = pipeline.render(request, PreviewTier::Thumbnail, cancellationSource.token());

    ASSERT_TRUE(result.hasValue());
    EXPECT_EQ(imageSize, result.value().image.size());
    EXPECT_EQ(4, computePermitPool.snapshot().permitHighWater);
    EXPECT_EQ(0, computePermitPool.snapshot().permitsInUse);
}

TEST(PreviewOrchestratorTest, RunsRasterPipelineOffThreadAndPublishesAnalyzedFrame)
{
    (void)test::application();
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const QString imagePath = QDir(directory.path()).filePath(QStringLiteral("sample.bmp"));
    ASSERT_TRUE(createBitmapFile(imagePath));
    ComputePermitPool computePermitPool(1);
    PreviewOrchestrator orchestrator(std::make_unique<FilePreviewPipeline>(
        QDir(directory.path()).filePath(QStringLiteral("cache")), computePermitPool));
    QEventLoop eventLoop;
    QTimer timeoutTimer;
    timeoutTimer.setSingleShot(true);
    std::vector<PreviewResult> frames;
    int completedCount = 0;
    int failedCount = 0;

    QObject::connect(&orchestrator, &PreviewOrchestrator::previewUpdated, [&frames](const PreviewResult& result) {
        frames.push_back(result);
    });
    QObject::connect(&orchestrator, &PreviewOrchestrator::previewCompleted, [&](types::RequestId) {
        ++completedCount;
        eventLoop.quit();
    });
    QObject::connect(&orchestrator, &PreviewOrchestrator::previewFailed, [&](const PreviewIssue&) {
        ++failedCount;
        eventLoop.quit();
    });
    QObject::connect(&timeoutTimer, &QTimer::timeout, &eventLoop, &QEventLoop::quit);

    const PreviewSubmissionResult submitted = orchestrator.submitPreview(makeRasterRequest(imagePath, 3, 7));
    ASSERT_TRUE(submitted.hasValue());
    timeoutTimer.start(5000);
    eventLoop.exec();

    ASSERT_EQ(1, completedCount);
    EXPECT_EQ(0, failedCount);
    ASSERT_EQ(1U, frames.size());
    EXPECT_EQ(submitted.value(), frames.front().requestId);
    EXPECT_EQ(imagePath, frames.front().photo.transientKey);
    EXPECT_EQ(3U, frames.front().photo.developRevision);
    EXPECT_EQ(7U, frames.front().previewSequence);
    EXPECT_EQ(PreviewTier::Standard, frames.front().tier);
    EXPECT_EQ(QSize(2, 1), frames.front().image.size());
    EXPECT_EQ(QColor(Qt::blue), frames.front().image.pixelColor(0, 0));
    EXPECT_EQ(PreviewRenderMode::Final, frames.front().renderMode);
    EXPECT_EQ(2U, frames.front().histogram.pixelCount);
    EXPECT_EQ(2U, frames.front().clipping.pixelCount);
    EXPECT_EQ(2, frames.front().hardClippingMap.width);
    EXPECT_EQ(1, frames.front().hardClippingMap.height);
    EXPECT_EQ(develop::HardClippingClass::Highlight, frames.front().hardClippingMap.classificationAt(0, 0));
    EXPECT_EQ(develop::HardClippingClass::Highlight, frames.front().hardClippingMap.classificationAt(1, 0));
    EXPECT_GE(frames.front().stats.queueWaitMs, 0);
    EXPECT_GE(frames.front().stats.totalMs, 0);
}

TEST(PreviewOrchestratorTest, CancelsBlockedRequestAndOnlyPublishesLatestRequest)
{
    (void)test::application();
    auto pipeline = std::make_unique<BlockingPreviewPipeline>();
    BlockingPreviewPipeline* const pipelineControl = pipeline.get();
    PreviewOrchestrator orchestrator(std::move(pipeline));
    const QString imagePath = QStringLiteral("C:/virtual/sample.bmp");
    std::vector<PreviewResult> frames;
    std::vector<types::RequestId> cancelledRequests;
    std::vector<types::RequestId> completedRequests;
    int failedCount = 0;
    QEventLoop eventLoop;
    QTimer timeoutTimer;
    timeoutTimer.setSingleShot(true);

    QObject::connect(&orchestrator, &PreviewOrchestrator::previewUpdated, [&frames](const PreviewResult& result) {
        frames.push_back(result);
    });
    QObject::connect(&orchestrator,
                     &PreviewOrchestrator::previewCancelled,
                     [&cancelledRequests](types::RequestId requestId) { cancelledRequests.push_back(requestId); });
    QObject::connect(&orchestrator, &PreviewOrchestrator::previewCompleted, [&](types::RequestId requestId) {
        completedRequests.push_back(requestId);
        eventLoop.quit();
    });
    QObject::connect(&orchestrator, &PreviewOrchestrator::previewFailed, [&](const PreviewIssue&) {
        ++failedCount;
        eventLoop.quit();
    });
    QObject::connect(&timeoutTimer, &QTimer::timeout, &eventLoop, &QEventLoop::quit);

    const PreviewSubmissionResult first = orchestrator.submitPreview(makeRasterRequest(imagePath, 1, 10));
    ASSERT_TRUE(first.hasValue());
    ASSERT_TRUE(pipelineControl->firstRenderStarted.tryAcquire(1, 5000));
    EXPECT_TRUE(orchestrator.cancelPreview(first.value()));
    const PreviewSubmissionResult second = orchestrator.submitPreview(makeRasterRequest(imagePath, 2, 11));
    ASSERT_TRUE(second.hasValue());
    pipelineControl->allowFirstRenderToFinish.release();
    timeoutTimer.start(5000);
    eventLoop.exec();

    ASSERT_EQ(1U, cancelledRequests.size());
    EXPECT_EQ(first.value(), cancelledRequests.front());
    ASSERT_EQ(1U, completedRequests.size());
    EXPECT_EQ(second.value(), completedRequests.front());
    EXPECT_EQ(0, failedCount);
    ASSERT_EQ(1U, frames.size());
    EXPECT_EQ(second.value(), frames.front().requestId);
    EXPECT_EQ(2U, frames.front().photo.developRevision);
    EXPECT_EQ(11U, frames.front().previewSequence);
}

TEST(PreviewOrchestratorTest, PropagatesExplicitCancellationIntoRunningPipeline)
{
    (void)test::application();
    const auto probe = std::make_shared<CancellationProbe>();
    PreviewOrchestrator orchestrator(std::make_unique<CancellationAwarePreviewPipeline>(probe));
    const PreviewSubmissionResult submitted =
        orchestrator.submitPreview(makeRasterRequest(QStringLiteral("C:/virtual/cancel.bmp"), 1, 1));
    ASSERT_TRUE(submitted.hasValue());
    ASSERT_TRUE(probe->renderStarted.tryAcquire(1, 5000));

    EXPECT_TRUE(orchestrator.cancelPreview(submitted.value()));

    EXPECT_TRUE(probe->cancellationObserved.tryAcquire(1, 5000));
    EXPECT_FALSE(probe->timedOut.load(std::memory_order_acquire));
}

TEST(PreviewOrchestratorTest, CancelsActivePipelineBeforeWaitingForShutdown)
{
    (void)test::application();
    const auto probe = std::make_shared<CancellationProbe>();

    {
        PreviewOrchestrator orchestrator(std::make_unique<CancellationAwarePreviewPipeline>(probe));
        const PreviewSubmissionResult submitted =
            orchestrator.submitPreview(makeRasterRequest(QStringLiteral("C:/virtual/shutdown.bmp"), 1, 1));
        ASSERT_TRUE(submitted.hasValue());
        ASSERT_TRUE(probe->renderStarted.tryAcquire(1, 5000));
    }

    EXPECT_TRUE(probe->cancellationObserved.tryAcquire(1, 5000));
    EXPECT_FALSE(probe->timedOut.load(std::memory_order_acquire));
}

TEST(PreviewOrchestratorTest, StreamsRawThumbnailBeforeStandardAndCompletesOnce)
{
    (void)test::application();
    PreviewOrchestrator orchestrator(std::make_unique<ProgressivePreviewPipeline>());
    PreviewRequest request = makeRasterRequest(QStringLiteral("C:/virtual/sample.cr3"), 4, 12);
    request.source.extension = QStringLiteral("cr3");
    request.source.displayName = QStringLiteral("sample.cr3");
    request.source.kind = types::SupportedFileKind::Raw;
    std::vector<PreviewResult> frames;
    int completedCount = 0;
    int failedCount = 0;
    QEventLoop eventLoop;
    QTimer timeoutTimer;
    timeoutTimer.setSingleShot(true);

    QObject::connect(&orchestrator, &PreviewOrchestrator::previewUpdated, [&frames](const PreviewResult& result) {
        frames.push_back(result);
    });
    QObject::connect(&orchestrator, &PreviewOrchestrator::previewCompleted, [&](types::RequestId) {
        ++completedCount;
        eventLoop.quit();
    });
    QObject::connect(&orchestrator, &PreviewOrchestrator::previewFailed, [&](const PreviewIssue&) {
        ++failedCount;
        eventLoop.quit();
    });
    QObject::connect(&timeoutTimer, &QTimer::timeout, &eventLoop, &QEventLoop::quit);

    const PreviewSubmissionResult submitted = orchestrator.submitPreview(std::move(request));
    ASSERT_TRUE(submitted.hasValue());
    timeoutTimer.start(5000);
    eventLoop.exec();

    EXPECT_EQ(1, completedCount);
    EXPECT_EQ(0, failedCount);
    ASSERT_EQ(2U, frames.size());
    EXPECT_EQ(PreviewTier::Thumbnail, frames[0].tier);
    EXPECT_EQ(QColor(Qt::red), frames[0].image.pixelColor(0, 0));
    EXPECT_EQ(PreviewTier::Standard, frames[1].tier);
    EXPECT_EQ(QColor(Qt::green), frames[1].image.pixelColor(0, 0));
}

TEST_P(PreviewDegradedSuccessTest, PublishesUsableTierWarningAndCompletedTerminal)
{
    (void)test::application();
    const PreviewTier failedTier = GetParam();
    PreviewOrchestrator orchestrator(std::make_unique<DegradedPreviewPipeline>(failedTier));
    PreviewRequest request = makeRasterRequest(QStringLiteral("C:/virtual/degraded.cr3"), 4, 13);
    request.source.extension = QStringLiteral("cr3");
    request.source.displayName = QStringLiteral("degraded.cr3");
    request.source.kind = types::SupportedFileKind::Raw;
    std::vector<PreviewResult> frames;
    std::vector<PreviewIssue> warnings;
    int completedCount = 0;
    int failedCount = 0;
    QEventLoop eventLoop;
    QTimer timeoutTimer;
    timeoutTimer.setSingleShot(true);

    QObject::connect(&orchestrator, &PreviewOrchestrator::previewUpdated, [&frames](const PreviewResult& result) {
        frames.push_back(result);
    });
    QObject::connect(&orchestrator, &PreviewOrchestrator::previewWarning, [&warnings](const PreviewIssue& issue) {
        warnings.push_back(issue);
    });
    QObject::connect(&orchestrator, &PreviewOrchestrator::previewCompleted, [&](types::RequestId) {
        ++completedCount;
        eventLoop.quit();
    });
    QObject::connect(&orchestrator, &PreviewOrchestrator::previewFailed, [&](const PreviewIssue&) {
        ++failedCount;
        eventLoop.quit();
    });
    QObject::connect(&timeoutTimer, &QTimer::timeout, &eventLoop, &QEventLoop::quit);

    const PreviewSubmissionResult submitted = orchestrator.submitPreview(std::move(request));
    ASSERT_TRUE(submitted.hasValue());
    timeoutTimer.start(5000);
    eventLoop.exec();

    EXPECT_EQ(1, completedCount);
    EXPECT_EQ(0, failedCount);
    ASSERT_EQ(1U, warnings.size());
    EXPECT_EQ(types::ErrorCode::DecodeFailed, warnings.front().error.code);
    ASSERT_EQ(1U, frames.size());
    EXPECT_EQ(failedTier == PreviewTier::Thumbnail ? PreviewTier::Standard : PreviewTier::Thumbnail,
              frames.front().tier);
}

INSTANTIATE_TEST_SUITE_P(ThumbnailAndStandard,
                         PreviewDegradedSuccessTest,
                         testing::Values(PreviewTier::Thumbnail, PreviewTier::Standard),
                         degradedPreviewCaseName);

TEST(PreviewOrchestratorTest, RejectsInvalidRequestBeforeQueueing)
{
    (void)test::application();
    auto pipeline = std::make_unique<BlockingPreviewPipeline>();
    PreviewOrchestrator orchestrator(std::move(pipeline));
    PreviewRequest request;

    const PreviewSubmissionResult submitted = orchestrator.submitPreview(request);

    ASSERT_TRUE(submitted.hasError());
    EXPECT_EQ(types::ErrorCode::InvalidArgument, submitted.error().code);
}

TEST(PreviewOrchestratorTest, RejectsAmbiguousCatalogAndTransientIdentity)
{
    (void)test::application();
    auto pipeline = std::make_unique<BlockingPreviewPipeline>();
    PreviewOrchestrator orchestrator(std::move(pipeline));
    PreviewRequest request = makeRasterRequest(QStringLiteral("C:/virtual/ambiguous.bmp"), 0, 0);
    request.photo.photoId = types::PhotoId{7};

    const PreviewSubmissionResult submitted = orchestrator.submitPreview(request);

    ASSERT_TRUE(submitted.hasError());
    EXPECT_EQ(types::ErrorCode::InvalidArgument, submitted.error().code);
}

TEST(PreviewPipelineTest, KeepsExactCanonicalSamplingAcrossDiskMemoryAndInteractiveSources)
{
    (void)test::application();
    QTemporaryDir directory;
    const QString path = QDir(directory.path()).filePath(QStringLiteral("source.bmp"));
    ASSERT_TRUE(createGradientBitmapFile(path, QSize{37, 29}));
    const QImage image(path);
    const QString root = QDir(directory.path()).filePath(QStringLiteral("cache"));
    preview::PreviewCache cache(root);
    const preview::PreviewSourceGrid grid{{101, 83}, {37, 29}, 1, true};
    ASSERT_TRUE(
        cache.store(path, preview::PreviewCacheTier::Standard, {37, 29}, image, QSize{101, 83}, grid).hasValue());
    ComputePermitPool permits(1);
    FilePreviewPipeline pipeline(root, permits);
    auto request = makeRasterRequest(path, 1, 1);
    request.source.kind = types::SupportedFileKind::Raw;
    request.targetSize = {37, 29};
    request.params.crop = {0.1, 0.2, 0.8, 0.9};
    request.params.rightAngleRotation = types::RightAngleRotation::Clockwise90;
    const types::CancellationSource cancellation;
    const auto disk = pipeline.render(request, PreviewTier::Standard, cancellation.token());
    ASSERT_TRUE(disk.hasValue()) << disk.error().message.toStdString();
    ASSERT_TRUE(disk.value().samplingGeometry);
    EXPECT_EQ(disk.value().samplingGeometry->canonicalFullGeometry, (types::PixelSize{83, 101}));
    EXPECT_EQ(disk.value().samplingGeometry->frameRegion, (types::PixelRect{8, 20, 59, 71}));
    EXPECT_EQ(disk.value().sourceSize, QSize(59, 71));
    EXPECT_EQ(disk.value().image.size(), QSize(21, 27));
    EXPECT_FALSE(disk.value().editableSourceGeometry);
    const auto memory = pipeline.render(request, PreviewTier::Standard, cancellation.token());
    ASSERT_TRUE(memory.hasValue());
    EXPECT_TRUE(memory.value().stats.sourceCacheHit);
    EXPECT_EQ(memory.value().image, disk.value().image);
    EXPECT_EQ(memory.value().samplingGeometry, disk.value().samplingGeometry);
    request.renderMode = PreviewRenderMode::Interactive;
    const auto interactive = pipeline.render(request, PreviewTier::Standard, cancellation.token());
    ASSERT_TRUE(interactive.hasValue());
    EXPECT_EQ(interactive.value().samplingGeometry, disk.value().samplingGeometry);
    EXPECT_EQ(interactive.value().image.size(), QSize(10, 13));
    EXPECT_EQ(interactive.value().histogram.pixelCount, 0);
    EXPECT_EQ(permits.snapshot().permitsInUse, 0);
}

// 목적: 작은 raster fixture의 기존 검증 baseline을 request context로 캡처
// 입력: fixture locator
// 출력: owner token/session과 실제 metadata/hash
[[nodiscard]] PreviewSourceReadContext fixtureReadContext(const QString& path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
    {
        return {};
    }
    const QFileInfo info(path);
    return {
        1,
        QStringLiteral("fixture-session"),
        path,
        preview::capturePreviewSourceBinding(path,
                                             {info.size(),
                                              info.lastModified().toMSecsSinceEpoch(),
                                              QCryptographicHash::hash(file.readAll(), QCryptographicHash::Sha256)})};
}

TEST(PreviewPipelineTest, CarriesBindingThroughFreshMemoryAndDiskWithoutPromotingUnboundPixels)
{
    (void)test::application();
    QTemporaryDir directory;
    const QString path = QDir(directory.path()).filePath(QStringLiteral("source.bmp"));
    ASSERT_TRUE(createBitmapFile(path));
    const QString root = QDir(directory.path()).filePath(QStringLiteral("cache"));
    ComputePermitPool permits(1);
    FilePreviewPipeline pipeline(root, permits);
    auto request = makeRasterRequest(path, 1, 1);
    const types::CancellationSource cancellation;
    const auto unbound = pipeline.render(request, PreviewTier::Thumbnail, cancellation.token());
    ASSERT_TRUE(unbound.hasValue());
    EXPECT_FALSE(unbound.value().sourceBinding);
    request.sourceReadContext = fixtureReadContext(path);
    ASSERT_TRUE(request.sourceReadContext->binding);
    const auto fresh = pipeline.render(request, PreviewTier::Thumbnail, cancellation.token());
    ASSERT_TRUE(fresh.hasValue()) << fresh.error().message.toStdString();
    EXPECT_FALSE(fresh.value().stats.sourceCacheHit);
    EXPECT_EQ(fresh.value().image, unbound.value().image);
    EXPECT_EQ(fresh.value().sourceBinding, request.sourceReadContext->binding);
    const auto memory = pipeline.render(request, PreviewTier::Thumbnail, cancellation.token());
    ASSERT_TRUE(memory.hasValue());
    EXPECT_TRUE(memory.value().stats.sourceCacheHit);
    EXPECT_EQ(memory.value().sourceBinding, fresh.value().sourceBinding);
    FilePreviewPipeline reloaded(root, permits);
    const auto disk = reloaded.render(request, PreviewTier::Thumbnail, cancellation.token());
    ASSERT_TRUE(disk.hasValue());
    EXPECT_TRUE(disk.value().stats.sourceCacheHit);
    EXPECT_EQ(disk.value().sourceBinding, fresh.value().sourceBinding);
    EXPECT_EQ(disk.value().image, fresh.value().image);
    EXPECT_FALSE(disk.value().editableSourceGeometry);
    EXPECT_EQ(permits.snapshot().permitsInUse, 0);
}

TEST(PreviewPipelineTest, RejectsChangedSourceAndInvalidContextBeforeDetailDecode)
{
    (void)test::application();
    QTemporaryDir directory;
    const QString path = QDir(directory.path()).filePath(QStringLiteral("source.bmp"));
    ASSERT_TRUE(createBitmapFile(path));
    ComputePermitPool permits(1);
    FilePreviewPipeline pipeline(directory.path(), permits);
    auto request = makeRasterRequest(path, 1, 1);
    request.sourceReadContext = fixtureReadContext(path);
    request.detailRegion = PreviewDetailRegion{0, 0, 1, 1};
    const types::CancellationSource cancellation;
    const auto valid = pipeline.render(request, PreviewTier::Thumbnail, cancellation.token());
    ASSERT_TRUE(valid.hasValue());
    EXPECT_EQ(valid.value().sourceBinding, request.sourceReadContext->binding);
    request.sourceReadContext->bindingToken = 0;
    const auto invalid = pipeline.render(request, PreviewTier::Thumbnail, cancellation.token());
    ASSERT_TRUE(invalid.hasError());
    EXPECT_EQ(invalid.error().code, types::ErrorCode::InvalidArgument);
    request.sourceReadContext->bindingToken = 1;
    QFile file(path);
    ASSERT_TRUE(file.open(QIODevice::Append));
    ASSERT_EQ(file.write("changed"), 7);
    file.close();
    const auto changed = pipeline.render(request, PreviewTier::Thumbnail, cancellation.token());
    ASSERT_TRUE(changed.hasError());
    EXPECT_EQ(changed.error().code, types::ErrorCode::Conflict);
    EXPECT_EQ(permits.snapshot().permitsInUse, 0);
}

TEST(PreviewPipelineTest, NativeToolDetailMatchesUncroppedPixelsOutsideCommittedCropAndAtBottomRight)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const QString path = QDir(directory.path()).filePath(QStringLiteral("tool-detail.bmp"));
    ASSERT_TRUE(createGradientBitmapFile(path, QSize{96, 72}));
    ComputePermitPool permits(1);
    FilePreviewPipeline pipeline(QDir(directory.path()).filePath(QStringLiteral("cache")), permits);
    auto fullRequest = makeRasterRequest(path, 1, 1);
    fullRequest.targetSize = {96, 96};
    fullRequest.params.rightAngleRotation = types::RightAngleRotation::Clockwise90;
    fullRequest.params.luminanceNoiseReduction = 0.4F;
    fullRequest.params.clarity = 0.3F;
    fullRequest.params.sharpeningAmount = 0.25F;
    fullRequest.params.sharpeningRadius = 2.0F;
    fullRequest.sourceReadContext = fixtureReadContext(path);
    const types::CancellationSource cancellation;
    const auto full = pipeline.render(fullRequest, PreviewTier::Thumbnail, cancellation.token());
    ASSERT_TRUE(full.hasValue());
    ASSERT_EQ(full.value().image.size(), QSize(72, 96));
    auto committed = fullRequest.params;
    committed.crop = {0.25, 0.25, 0.75, 0.75};
    for (const PreviewDetailRegion region : {PreviewDetailRegion{0, 0, 6, 7}, {66, 89, 6, 7}})
    {
        auto detailRequest = fullRequest;
        detailRequest.params = committed;
        detailRequest.params.crop = {};
        detailRequest.role = client::PreviewFrameRole::Detail;
        detailRequest.targetSize = {static_cast<int>(region.width), static_cast<int>(region.height)};
        detailRequest.detailRegion = region;
        const auto detail = pipeline.render(detailRequest, PreviewTier::Standard, cancellation.token());
        ASSERT_TRUE(detail.hasValue());
        ASSERT_TRUE(detail.value().samplingGeometry);
        EXPECT_EQ(detail.value().samplingGeometry->frameRegion,
                  (types::PixelRect{region.x, region.y, region.width, region.height}));
        EXPECT_EQ(detail.value().sourceSize, QSize(72, 96));
        const auto expected = full.value().image.copy(static_cast<int>(region.x),
                                                      static_cast<int>(region.y),
                                                      static_cast<int>(region.width),
                                                      static_cast<int>(region.height));
        EXPECT_EQ(detail.value().image.convertToFormat(QImage::Format_RGBA8888), expected);
        EXPECT_EQ(detail.value().sourceBinding, fullRequest.sourceReadContext->binding);
    }
    EXPECT_EQ(committed.crop, (types::NormalizedCrop{0.25, 0.25, 0.75, 0.75}));
    EXPECT_EQ(permits.snapshot().permitsInUse, 0);
}

}  // namespace
}  // namespace flexraw::core::orchestration
