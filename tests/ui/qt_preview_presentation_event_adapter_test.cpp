#include <algorithm>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <utility>
#include <vector>

#include <QByteArray>
#include <QColor>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QIODevice>
#include <QImage>
#include <QSemaphore>
#include <QTemporaryDir>
#include <QThread>

#include <gtest/gtest.h>

#include "catalog_orchestrator.h"
#include "editor_orchestrator.h"
#include "geometry_processing.h"
#include "preview_orchestrator.h"
#include "preview_pipeline.h"
#include "qt_preview_presentation_event_adapter.h"

namespace flexraw::ui::facade
{
namespace
{

class PresentationPreviewPipeline final : public core::orchestration::IPreviewPipeline
{
public:
    // 목적: Preview presentation adapter test용 deterministic frame과 analysis 생성
    // 입력: request/tier/cancellationToken: identity와 cancellation contract를 위한 context
    // 출력: known-color 2x1 image와 fixed analysis count
    [[nodiscard]] core::orchestration::PreviewPipelineResult render(
        const core::orchestration::PreviewRequest&,
        core::orchestration::PreviewTier,
        const core::types::CancellationToken& cancellationToken) override
    {
        if (cancellationToken.isCancellationRequested())
        {
            return core::orchestration::PreviewPipelineResult::failure(
                {core::types::ErrorCode::Cancelled, QStringLiteral("Presentation test request was cancelled.")});
        }
        QImage image(2, 1, QImage::Format_RGBA8888);
        image.setPixelColor(0, 0, QColor(10, 20, 30, 40));
        image.setPixelColor(1, 0, QColor(50, 60, 70, 80));
        core::develop::ImageHistogram histogram;
        histogram.red[10] = 2;
        histogram.pixelCount = 2;
        core::develop::ClippingSummary clipping;
        clipping.shadowPixelCount = 1;
        clipping.highlightPixelCount = 1;
        clipping.pixelCount = 2;
        clipping.nearShadowPixelCount = 2;
        clipping.nearHighlightPixelCount = 1;
        core::develop::HardClippingMap hardClippingMap{
            2,
            1,
            std::make_shared<const std::vector<std::uint8_t>>(std::vector<std::uint8_t>{0x09}),
        };
        return core::orchestration::PreviewPipelineResult::success(
            {std::move(image), std::move(histogram), clipping, {}, std::move(hardClippingMap), QSize{6000, 4000}});
    }
};

class ComparisonPreviewPipeline final : public core::orchestration::IPreviewPipeline
{
public:
    // 목적: 기본 Develop Preview만 선택적으로 실패시키는 test pipeline 구성
    // 입력: failBaseline: 기본 recipe 실패 여부를 공유하는 state
    // 출력: 두 recipe를 색으로 구분하는 deterministic pipeline
    explicit ComparisonPreviewPipeline(std::shared_ptr<std::atomic_bool> failBaseline)
        : m_failBaseline(std::move(failBaseline))
    {}

    // 목적: Before와 After를 구별하고 실패 시 일반 Preview와 격리되는지 검사
    // 입력: request: Develop recipe, tier/token: test execution context
    // 출력: 기본 recipe는 red, 보정 recipe는 blue 또는 실패
    [[nodiscard]] core::orchestration::PreviewPipelineResult render(const core::orchestration::PreviewRequest& request,
                                                                    core::orchestration::PreviewTier,
                                                                    const core::types::CancellationToken&) override
    {
        const bool baseline = request.params.exposureEv == 0.0F;
        if (baseline && m_failBaseline->load())
        {
            return core::orchestration::PreviewPipelineResult::failure(
                {core::types::ErrorCode::Unknown, QStringLiteral("Comparison test failure.")});
        }
        QImage image(2, 1, QImage::Format_RGBA8888);
        image.fill(baseline ? Qt::red : Qt::blue);
        return core::orchestration::PreviewPipelineResult::success({image, {}, {}, {}});
    }

private:
    std::shared_ptr<std::atomic_bool> m_failBaseline;
};

struct ProgressiveCancellationProbe
{
    QSemaphore standardStarted;
    QSemaphore cancellationObserved;
    std::atomic_bool timedOut{false};
};

class ProgressiveCancellationPipeline final : public core::orchestration::IPreviewPipeline
{
public:
    // 목적: progressive frame 뒤 running Standard 취소를 관찰할 shared state 저장
    // 입력: probe: Standard 시작·취소 관찰과 timeout state
    // 출력: cancellation-aware progressive test pipeline
    explicit ProgressiveCancellationPipeline(std::shared_ptr<ProgressiveCancellationProbe> probe)
        : m_probe(std::move(probe))
    {}

    // 목적: Thumbnail은 즉시 발행하고 Standard는 cooperative cancellation까지 대기
    // 입력: request: 미사용, tier: progressive 단계, cancellationToken: Standard 취소 관찰 token
    // 출력: Thumbnail frame 또는 cancellation failure
    [[nodiscard]] core::orchestration::PreviewPipelineResult render(
        const core::orchestration::PreviewRequest&,
        core::orchestration::PreviewTier tier,
        const core::types::CancellationToken& cancellationToken) override
    {
        if (tier == core::orchestration::PreviewTier::Thumbnail)
        {
            QImage image(2, 1, QImage::Format_RGBA8888);
            image.fill(Qt::red);
            core::develop::ImageHistogram histogram;
            histogram.pixelCount = 2;
            core::develop::ClippingSummary clipping;
            clipping.pixelCount = 2;
            return core::orchestration::PreviewPipelineResult::success({image, histogram, clipping, {}});
        }

        m_probe->standardStarted.release();
        for (int attempt = 0; attempt < 5000; ++attempt)
        {
            if (cancellationToken.isCancellationRequested())
            {
                m_probe->cancellationObserved.release();
                return core::orchestration::PreviewPipelineResult::failure(
                    {core::types::ErrorCode::Cancelled, QStringLiteral("Cancellation observed by presentation test.")});
            }
            QThread::msleep(1);
        }

        m_probe->timedOut.store(true, std::memory_order_release);
        return core::orchestration::PreviewPipelineResult::failure(
            {core::types::ErrorCode::Unknown, QStringLiteral("Timed out waiting for presentation cancellation.")});
    }

private:
    std::shared_ptr<ProgressiveCancellationProbe> m_probe;
};

struct CropCancellationProbe
{
    std::atomic_bool block{false};
    QSemaphore renderStarted;
    QSemaphore cancellationObserved;
};

class CropCancellationPipeline final : public core::orchestration::IPreviewPipeline
{
public:
    // 목적: crop-edit request만 cooperative cancellation까지 대기할 shared state 저장
    // 입력: probe: block 여부와 시작·취소 관찰 semaphore
    // 출력: cancellation-aware deterministic pipeline
    explicit CropCancellationPipeline(std::shared_ptr<CropCancellationProbe> probe) : m_probe(std::move(probe)) {}

    // 목적: 초기 Preview는 즉시 완료하고 crop-edit request는 cancel을 관찰
    // 입력: request/tier: 미사용, cancellationToken: cancel 전달 확인 token
    // 출력: deterministic frame 또는 cancellation failure
    [[nodiscard]] core::orchestration::PreviewPipelineResult render(
        const core::orchestration::PreviewRequest&,
        core::orchestration::PreviewTier,
        const core::types::CancellationToken& cancellationToken) override
    {
        if (!m_probe->block.load(std::memory_order_acquire))
        {
            QImage image(4, 3, QImage::Format_RGBA8888);
            image.fill(Qt::green);
            return core::orchestration::PreviewPipelineResult::success({image, {}, {}, {}});
        }

        m_probe->renderStarted.release();
        for (int attempt = 0; attempt < 5000; ++attempt)
        {
            if (cancellationToken.isCancellationRequested())
            {
                m_probe->cancellationObserved.release();
                return core::orchestration::PreviewPipelineResult::failure(
                    {core::types::ErrorCode::Cancelled, QStringLiteral("Crop cancellation observed.")});
            }
            QThread::msleep(1);
        }
        return core::orchestration::PreviewPipelineResult::failure(
            {core::types::ErrorCode::Unknown, QStringLiteral("Timed out waiting for crop cancellation.")});
    }

private:
    std::shared_ptr<CropCancellationProbe> m_probe;
};

class ProjectionFailureAfterFramePipeline final : public core::orchestration::IPreviewPipeline
{
public:
    // 목적: valid Thumbnail 뒤 DisplayFrame으로 변환할 수 없는 Standard image 생성
    // 입력: request/cancellationToken: 미사용, tier: valid 또는 null image 단계
    // 출력: pipeline 관점에서는 두 tier 모두 성공한 frame
    [[nodiscard]] core::orchestration::PreviewPipelineResult render(const core::orchestration::PreviewRequest&,
                                                                    core::orchestration::PreviewTier tier,
                                                                    const core::types::CancellationToken&) override
    {
        QImage image;
        if (tier == core::orchestration::PreviewTier::Thumbnail)
        {
            image = QImage(2, 1, QImage::Format_RGBA8888);
            image.fill(Qt::red);
        }
        core::develop::ImageHistogram histogram;
        histogram.pixelCount = image.isNull() ? 0 : 2;
        core::develop::ClippingSummary clipping;
        clipping.pixelCount = histogram.pixelCount;
        return core::orchestration::PreviewPipelineResult::success({image, histogram, clipping, {}});
    }
};

// 목적: Preview presentation test source file 생성
// 입력: path: temporary source 경로
// 출력: test bytes 전체 기록 성공 여부
[[nodiscard]] bool writeSourceFile(const QString& path)
{
    QFile file(path);
    const QByteArray contents("preview-presentation-source");
    return file.open(QIODevice::WriteOnly | QIODevice::Truncate) && file.write(contents) == contents.size() &&
           file.flush();
}

// 목적: Qt event를 처리하며 Preview presentation predicate를 bounded wait
// 입력: condition: event collection 상태 predicate, timeoutMs: 제한 시간
// 출력: 제한 시간 안에 condition이 true이면 true
[[nodiscard]] bool waitForCondition(const std::function<bool()>& condition, int timeoutMs = 3000)
{
    QElapsedTimer timeout;
    timeout.start();
    while (timeout.elapsed() < timeoutMs)
    {
        if (condition())
        {
            return true;
        }
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        QThread::msleep(1);
    }
    return condition();
}

TEST(QtPreviewPresentationEventAdapterTest, DeliversInitialSnapshotAndValidatesViewportCommand)
{
    core::orchestration::PreviewOrchestrator previewOrchestrator(std::make_unique<PresentationPreviewPipeline>());
    core::orchestration::CatalogOrchestrator catalogOrchestrator;
    core::orchestration::EditorOrchestrator editorOrchestrator(previewOrchestrator, catalogOrchestrator);
    QtPreviewPresentationEventAdapter adapter(editorOrchestrator);
    std::vector<core::client::PreviewPresentationEvent> events;
    bool subscribeReturned = false;
    bool reenteredSubscribe = false;

    const core::client::PreviewPresentationSubscriptionResult subscription = adapter.subscribeToPreviewPresentation(
        [&events, &subscribeReturned, &reenteredSubscribe](const core::client::PreviewPresentationEvent& event) {
            reenteredSubscribe = reenteredSubscribe || !subscribeReturned;
            events.push_back(event);
        });
    subscribeReturned = true;

    ASSERT_TRUE(subscription.hasValue());
    ASSERT_TRUE(waitForCondition([&events] { return events.size() == 1; }));
    EXPECT_FALSE(reenteredSubscribe);
    EXPECT_TRUE(events.front().initial);
    EXPECT_FALSE(events.front().snapshot.viewport.has_value());
    EXPECT_FALSE(events.front().snapshot.selectedPhotoId.has_value());
    EXPECT_FALSE(events.front().snapshot.currentFrame.has_value());
    EXPECT_TRUE(editorOrchestrator.setPreviewViewport({{0, 480}}).hasError());
    ASSERT_TRUE(editorOrchestrator.setPreviewViewport({{800, 600}}).hasValue());
    ASSERT_TRUE(waitForCondition([&events] { return events.size() >= 2; }));
    ASSERT_TRUE(events.back().snapshot.viewport.has_value());
    EXPECT_EQ(core::client::PreviewViewport({800, 600}), *events.back().snapshot.viewport);
}

TEST(QtPreviewPresentationEventAdapterTest, ComparisonEventsKeepCapturedIdentityAndDoNotReplaceAfter)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const QString sourcePath = QDir(directory.path()).filePath(QStringLiteral("comparison.jpg"));
    ASSERT_TRUE(writeSourceFile(sourcePath));
    auto failBaseline = std::make_shared<std::atomic_bool>(false);
    core::orchestration::PreviewOrchestrator previewOrchestrator(
        std::make_unique<ComparisonPreviewPipeline>(failBaseline));
    core::orchestration::CatalogOrchestrator catalogOrchestrator;
    ASSERT_TRUE(
        catalogOrchestrator.openCatalog(QDir(directory.path()).filePath(QStringLiteral("catalog.flexraw-catalog")))
            .hasValue());
    core::orchestration::EditorOrchestrator editor(previewOrchestrator, catalogOrchestrator);
    QtPreviewPresentationEventAdapter adapter(editor);
    std::vector<core::client::PreviewPresentationEvent> events;
    const auto subscription = adapter.subscribeToPreviewPresentation(
        [&events](const core::client::PreviewPresentationEvent& event) { events.push_back(event); });
    ASSERT_TRUE(subscription.hasValue());
    const core::catalog::CatalogEntry entry{{sourcePath,
                                             QStringLiteral("jpg"),
                                             QStringLiteral("comparison.jpg"),
                                             core::types::SupportedFileKind::RasterImage},
                                            core::types::FileScanStatus::Ready};
    ASSERT_TRUE(editor.activatePhoto(entry, QSize{640, 480}).hasValue());
    core::client::EditorDevelopParams params = editor.editorSnapshot().params;
    params.exposureEv = 1.0F;
    ASSERT_TRUE(editor.updateDevelopParams({params}).hasValue());
    ASSERT_TRUE(waitForCondition([&events] {
        return !events.empty() && events.back().snapshot.currentFrame.has_value() &&
               events.back().snapshot.currentFrame->frame.bytes()[0] == 255;
    }));

    const auto started = editor.setPreviewComparison({true});
    ASSERT_TRUE(started.hasValue());
    ASSERT_TRUE(started.value().activeRequestId.has_value());
    const auto comparisonId = *started.value().activeRequestId;
    ASSERT_TRUE(waitForCondition([&events, comparisonId] {
        return std::any_of(events.cbegin(), events.cend(), [comparisonId](const auto& event) {
            return event.comparison.has_value() && event.comparison->terminal.has_value() &&
                   event.comparison->terminal->requestId == comparisonId;
        });
    }));
    const auto comparisonFrame = std::find_if(events.cbegin(), events.cend(), [comparisonId](const auto& event) {
        return event.comparison.has_value() && event.comparison->frameUpdated &&
               event.snapshot.comparison.baselineFrame.has_value() &&
               event.snapshot.comparison.baselineFrame->requestId == comparisonId;
    });
    ASSERT_NE(events.cend(), comparisonFrame);
    EXPECT_EQ(255U, comparisonFrame->snapshot.currentFrame->frame.bytes()[0]);
    EXPECT_EQ(0U, comparisonFrame->snapshot.comparison.baselineFrame->frame.bytes()[0]);
    EXPECT_EQ(255U, comparisonFrame->snapshot.comparison.baselineFrame->frame.bytes()[2]);
    EXPECT_NE(comparisonFrame->snapshot.currentFrame->requestId, comparisonId);
    EXPECT_EQ(comparisonFrame->snapshot.comparison.baselineFrame->capturedDevelopRevision,
              editor.editorSnapshot().developRevision);
    const auto terminal = std::find_if(events.cbegin(), events.cend(), [comparisonId](const auto& event) {
        return event.comparison.has_value() && event.comparison->terminal.has_value() &&
               event.comparison->terminal->requestId == comparisonId;
    });
    EXPECT_EQ(core::client::PreviewTerminalState::Completed, terminal->comparison->terminal->state);
    EXPECT_FALSE(terminal->snapshot.comparison.activeRequestId.has_value());
    EXPECT_TRUE(terminal->snapshot.currentFrame.has_value());

    params.exposureEv = 2.0F;
    ASSERT_TRUE(editor.updateDevelopParams({params}).hasValue());
    ASSERT_TRUE(waitForCondition([&events] {
        return !events.empty() && events.back().snapshot.currentFrame.has_value() &&
               events.back().snapshot.currentFrame->developRevision.value > 1;
    }));
    ASSERT_TRUE(events.back().snapshot.comparison.baselineFrame.has_value());
    EXPECT_EQ(comparisonId, events.back().snapshot.comparison.baselineFrame->requestId);
    ASSERT_TRUE(editor.setPreviewViewport({{800, 600}}).hasValue());
    ASSERT_TRUE(waitForCondition([&events] {
        return !events.empty() && !events.back().snapshot.comparison.enabled &&
               !events.back().snapshot.comparison.baselineFrame.has_value();
    }));
    ASSERT_TRUE(
        waitForCondition([&events] { return !events.empty() && events.back().snapshot.currentFrame.has_value(); }));
    failBaseline->store(true);
    const auto failing = editor.setPreviewComparison({true});
    ASSERT_TRUE(failing.hasValue());
    ASSERT_TRUE(failing.value().activeRequestId.has_value());
    const auto failedId = *failing.value().activeRequestId;
    ASSERT_TRUE(waitForCondition([&events, failedId] {
        return std::any_of(events.cbegin(), events.cend(), [failedId](const auto& event) {
            return event.comparison.has_value() && event.comparison->terminal.has_value() &&
                   event.comparison->terminal->requestId == failedId;
        });
    }));
    const auto failed = std::find_if(events.cbegin(), events.cend(), [failedId](const auto& event) {
        return event.comparison.has_value() && event.comparison->terminal.has_value() &&
               event.comparison->terminal->requestId == failedId;
    });
    EXPECT_EQ(core::client::PreviewTerminalState::Failed, failed->comparison->terminal->state);
    EXPECT_TRUE(failed->comparison->terminal->error.has_value());
    EXPECT_FALSE(failed->snapshot.comparison.enabled);
    EXPECT_FALSE(failed->snapshot.comparison.baselineFrame.has_value());
    EXPECT_TRUE(failed->snapshot.currentFrame.has_value());
}

TEST(QtPreviewPresentationEventAdapterTest, CropEditingPublishesFullFrameAndExactCompletedTerminal)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const QString sourcePath = QDir(directory.path()).filePath(QStringLiteral("crop.jpg"));
    ASSERT_TRUE(writeSourceFile(sourcePath));
    core::orchestration::PreviewOrchestrator previewOrchestrator(std::make_unique<PresentationPreviewPipeline>());
    core::orchestration::CatalogOrchestrator catalogOrchestrator;
    ASSERT_TRUE(
        catalogOrchestrator.openCatalog(QDir(directory.path()).filePath(QStringLiteral("catalog.flexraw-catalog")))
            .hasValue());
    core::orchestration::EditorOrchestrator editor(previewOrchestrator, catalogOrchestrator);
    QtPreviewPresentationEventAdapter adapter(editor);
    std::vector<core::client::PreviewPresentationEvent> events;
    const auto subscription = adapter.subscribeToPreviewPresentation(
        [&events](const core::client::PreviewPresentationEvent& event) { events.push_back(event); });
    ASSERT_TRUE(subscription.hasValue());
    const core::catalog::CatalogEntry entry{
        {sourcePath, QStringLiteral("jpg"), QStringLiteral("crop.jpg"), core::types::SupportedFileKind::RasterImage},
        core::types::FileScanStatus::Ready};
    ASSERT_TRUE(editor.activatePhoto(entry, QSize{640, 480}).hasValue());
    ASSERT_TRUE(waitForCondition([&events] {
        return !events.empty() && events.back().snapshot.currentFrame.has_value() &&
               !events.back().snapshot.activeRequestId.has_value();
    }));
    core::client::EditorDevelopParams params = editor.editorSnapshot().params;
    params.crop = {0.2, 0.1, 0.8, 0.9};
    ASSERT_TRUE(editor.updateDevelopParams({params}).hasValue());
    ASSERT_TRUE(waitForCondition([&events, &editor] {
        return !events.empty() && events.back().snapshot.currentFrame.has_value() &&
               events.back().snapshot.currentFrame->developRevision == editor.editorSnapshot().developRevision &&
               !events.back().snapshot.activeRequestId.has_value();
    }));
    const core::client::PreviewRequestId normalRequestId = events.back().snapshot.currentFrame->requestId;

    const core::client::PreviewCropEditingResult started = editor.setPreviewCropEditing({true});
    ASSERT_TRUE(started.hasValue());
    ASSERT_TRUE(started.value().activeRequestId.has_value());
    const core::client::PreviewRequestId cropRequestId = *started.value().activeRequestId;
    ASSERT_TRUE(waitForCondition([&events, cropRequestId] {
        return std::any_of(events.cbegin(), events.cend(), [cropRequestId](const auto& event) {
            return event.cropEditing.has_value() && event.cropEditing->terminal.has_value() &&
                   event.cropEditing->terminal->requestId == cropRequestId;
        });
    }));

    const auto startEvent = std::find_if(events.cbegin(), events.cend(), [cropRequestId](const auto& event) {
        return event.cropEditing.has_value() && event.cropEditing->requestStarted &&
               event.snapshot.cropEditing.activeRequestId == cropRequestId;
    });
    const auto frameEvent = std::find_if(events.cbegin(), events.cend(), [cropRequestId](const auto& event) {
        return event.cropEditing.has_value() && event.cropEditing->frameUpdated &&
               event.snapshot.cropEditing.fullFrame.has_value() &&
               event.snapshot.cropEditing.fullFrame->requestId == cropRequestId;
    });
    const auto terminalEvent = std::find_if(events.cbegin(), events.cend(), [cropRequestId](const auto& event) {
        return event.cropEditing.has_value() && event.cropEditing->terminal.has_value() &&
               event.cropEditing->terminal->requestId == cropRequestId;
    });
    ASSERT_NE(events.cend(), startEvent);
    ASSERT_NE(events.cend(), frameEvent);
    ASSERT_NE(events.cend(), terminalEvent);
    ASSERT_TRUE(frameEvent->snapshot.currentFrame.has_value());
    EXPECT_EQ(normalRequestId, frameEvent->snapshot.currentFrame->requestId);
    EXPECT_EQ(startEvent->snapshot.developRevision,
              frameEvent->snapshot.cropEditing.fullFrame->capturedDevelopRevision);
    EXPECT_EQ(startEvent->snapshot.previewSequence,
              frameEvent->snapshot.cropEditing.fullFrame->capturedPreviewSequence);
    EXPECT_EQ(core::client::PreviewTerminalState::Completed, terminalEvent->cropEditing->terminal->state);
    EXPECT_EQ(startEvent->snapshot.selectedPhotoId, terminalEvent->cropEditing->terminal->photoId);
    EXPECT_EQ(startEvent->snapshot.developRevision, terminalEvent->cropEditing->terminal->developRevision);
    EXPECT_EQ(startEvent->snapshot.previewSequence, terminalEvent->cropEditing->terminal->previewSequence);
    EXPECT_TRUE(terminalEvent->snapshot.cropEditing.enabled);
    EXPECT_FALSE(terminalEvent->snapshot.cropEditing.activeRequestId.has_value());
    EXPECT_TRUE(terminalEvent->snapshot.cropEditing.fullFrame.has_value());

    const auto resizeEventStart = events.size();
    ASSERT_TRUE(editor.setPreviewViewport({{800, 600}}).hasValue());
    ASSERT_TRUE(waitForCondition([&events, cropRequestId] {
        const auto& crop = events.back().snapshot.cropEditing;
        return crop.enabled && crop.fullFrame && crop.fullFrame->requestId != cropRequestId && !crop.activeRequestId;
    }));
    const auto resized = *events.back().snapshot.cropEditing.fullFrame;
    EXPECT_EQ(events.back().snapshot.viewport, core::client::PreviewViewport({800, 600}));
    EXPECT_EQ(resized.capturedPreviewSequence, events.back().snapshot.previewSequence);
    EXPECT_EQ(resized.capturedContext, editor.acceptedPreviewContext(core::client::PreviewFrameRole::EditableTool));
    EXPECT_FALSE(resized.frameProjection);
    EXPECT_FALSE(events.back().snapshot.editableSource.enabled);
    EXPECT_TRUE(std::any_of(events.cbegin() + resizeEventStart, events.cend(), [](const auto& event) {
        return event.cropEditing && event.snapshot.cropEditing.enabled && !event.snapshot.cropEditing.fullFrame;
    }));
    EXPECT_EQ(1, std::count_if(events.cbegin() + resizeEventStart, events.cend(), [&](const auto& event) {
                  return event.cropEditing && event.cropEditing->terminal &&
                         event.cropEditing->terminal->requestId == resized.requestId &&
                         event.cropEditing->terminal->state == core::client::PreviewTerminalState::Completed;
              }));
    ASSERT_TRUE(editor.setPreviewCropEditing({false}).hasValue());
    ASSERT_TRUE(waitForCondition([&events] {
        return !events.back().snapshot.cropEditing.enabled && !events.back().snapshot.cropEditing.fullFrame;
    }));
}

TEST(QtPreviewPresentationEventAdapterTest, CropEditingCancelUsesCapturedIdentityExactlyOnce)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const QString sourcePath = QDir(directory.path()).filePath(QStringLiteral("crop-cancel.jpg"));
    ASSERT_TRUE(writeSourceFile(sourcePath));
    auto probe = std::make_shared<CropCancellationProbe>();
    core::orchestration::PreviewOrchestrator previewOrchestrator(std::make_unique<CropCancellationPipeline>(probe));
    core::orchestration::CatalogOrchestrator catalogOrchestrator;
    ASSERT_TRUE(
        catalogOrchestrator.openCatalog(QDir(directory.path()).filePath(QStringLiteral("catalog.flexraw-catalog")))
            .hasValue());
    core::orchestration::EditorOrchestrator editor(previewOrchestrator, catalogOrchestrator);
    QtPreviewPresentationEventAdapter adapter(editor);
    std::vector<core::client::PreviewPresentationEvent> events;
    const auto subscription = adapter.subscribeToPreviewPresentation(
        [&events](const core::client::PreviewPresentationEvent& event) { events.push_back(event); });
    ASSERT_TRUE(subscription.hasValue());
    const core::catalog::CatalogEntry entry{{sourcePath,
                                             QStringLiteral("jpg"),
                                             QStringLiteral("crop-cancel.jpg"),
                                             core::types::SupportedFileKind::RasterImage},
                                            core::types::FileScanStatus::Ready};
    ASSERT_TRUE(editor.activatePhoto(entry, QSize{640, 480}).hasValue());
    ASSERT_TRUE(waitForCondition([&events] {
        return !events.empty() && events.back().snapshot.currentFrame.has_value() &&
               !events.back().snapshot.activeRequestId.has_value();
    }));

    probe->block.store(true, std::memory_order_release);
    const auto started = editor.setPreviewCropEditing({true});
    ASSERT_TRUE(started.hasValue());
    ASSERT_TRUE(started.value().activeRequestId.has_value());
    const core::client::PreviewRequestId cropRequestId = *started.value().activeRequestId;
    ASSERT_TRUE(probe->renderStarted.tryAcquire(1, 2000));
    ASSERT_TRUE(editor.setPreviewCropEditing({false}).hasValue());
    ASSERT_TRUE(probe->cancellationObserved.tryAcquire(1, 2000));
    ASSERT_TRUE(waitForCondition([&events, cropRequestId] {
        return std::count_if(events.cbegin(), events.cend(), [cropRequestId](const auto& event) {
                   return event.cropEditing.has_value() && event.cropEditing->terminal.has_value() &&
                          event.cropEditing->terminal->requestId == cropRequestId;
               }) == 1;
    }));
    const auto terminal = std::find_if(events.cbegin(), events.cend(), [cropRequestId](const auto& event) {
        return event.cropEditing.has_value() && event.cropEditing->terminal.has_value() &&
               event.cropEditing->terminal->requestId == cropRequestId;
    });
    ASSERT_NE(events.cend(), terminal);
    EXPECT_EQ(core::client::PreviewTerminalState::Cancelled, terminal->cropEditing->terminal->state);
    EXPECT_FALSE(terminal->snapshot.cropEditing.enabled);
    EXPECT_FALSE(terminal->snapshot.cropEditing.activeRequestId.has_value());
    EXPECT_FALSE(terminal->snapshot.cropEditing.fullFrame.has_value());
}

TEST(QtPreviewPresentationEventAdapterTest, PublishesFrameAnalysisAndExactCompletedTerminal)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const QString sourcePath = QDir(directory.path()).filePath(QStringLiteral("presented.jpg"));
    const QString catalogPath = QDir(directory.path()).filePath(QStringLiteral("presented.flexraw-catalog"));
    ASSERT_TRUE(writeSourceFile(sourcePath));
    core::orchestration::PreviewOrchestrator previewOrchestrator(std::make_unique<PresentationPreviewPipeline>());
    core::orchestration::CatalogOrchestrator catalogOrchestrator;
    ASSERT_TRUE(catalogOrchestrator.openCatalog(catalogPath).hasValue());
    core::orchestration::EditorOrchestrator editorOrchestrator(previewOrchestrator, catalogOrchestrator);
    QtPreviewPresentationEventAdapter adapter(editorOrchestrator);
    std::vector<core::client::PreviewPresentationEvent> events;
    const core::client::PreviewPresentationSubscriptionResult subscription = adapter.subscribeToPreviewPresentation(
        [&events](const core::client::PreviewPresentationEvent& event) { events.push_back(event); });
    ASSERT_TRUE(subscription.hasValue());
    const core::catalog::CatalogEntry entry{
        {sourcePath,
         QStringLiteral("jpg"),
         QStringLiteral("presented.jpg"),
         core::types::SupportedFileKind::RasterImage},
        core::types::FileScanStatus::Ready,
    };

    ASSERT_TRUE(editorOrchestrator.activatePhoto(entry, QSize{640, 480}).hasValue());
    ASSERT_TRUE(waitForCondition([&events] {
        return std::any_of(events.cbegin(), events.cend(), [](const auto& event) {
            return event.terminal.has_value() && event.terminal->state == core::client::PreviewTerminalState::Completed;
        });
    }));

    const auto started =
        std::find_if(events.cbegin(), events.cend(), [](const auto& event) { return event.requestStarted; });
    const auto frame =
        std::find_if(events.cbegin(), events.cend(), [](const auto& event) { return event.frameUpdated; });
    const auto terminal = std::find_if(events.cbegin(), events.cend(), [](const auto& event) {
        return event.terminal.has_value() && event.terminal->state == core::client::PreviewTerminalState::Completed;
    });
    ASSERT_NE(events.cend(), started);
    ASSERT_NE(events.cend(), frame);
    ASSERT_NE(events.cend(), terminal);
    ASSERT_TRUE(started->snapshot.activeRequestId.has_value());
    ASSERT_TRUE(frame->snapshot.currentFrame.has_value());
    ASSERT_TRUE(terminal->terminal->requestId.has_value());
    EXPECT_EQ(started->snapshot.activeRequestId, terminal->terminal->requestId);
    EXPECT_EQ(started->snapshot.selectedPhotoId, terminal->terminal->photoId);
    EXPECT_EQ(started->snapshot.developRevision, terminal->terminal->developRevision);
    EXPECT_FALSE(terminal->snapshot.activeRequestId.has_value());
    EXPECT_EQ(core::client::PreviewFrameTier::Standard, frame->snapshot.currentFrame->tier);
    EXPECT_EQ(core::client::PreviewPresentationMode::Final, frame->snapshot.currentFrame->mode);
    EXPECT_EQ(2U, frame->snapshot.currentFrame->frame.width());
    EXPECT_EQ(1U, frame->snapshot.currentFrame->frame.height());
    EXPECT_EQ(30U, frame->snapshot.currentFrame->frame.bytes()[0]);
    ASSERT_TRUE(frame->snapshot.currentFrame->analysis.has_value());
    EXPECT_EQ(2U, frame->snapshot.currentFrame->analysis->histogram.pixelCount);
    EXPECT_EQ(2U, frame->snapshot.currentFrame->analysis->histogram.red[10]);
    EXPECT_EQ(1U, frame->snapshot.currentFrame->analysis->clipping.shadowPixelCount);
    EXPECT_EQ(2U, frame->snapshot.currentFrame->analysis->clipping.nearShadowPixelCount);
    EXPECT_EQ(1U, frame->snapshot.currentFrame->analysis->clipping.nearHighlightPixelCount);
    ASSERT_TRUE(frame->snapshot.currentFrame->sourceGeometry.has_value());
    EXPECT_EQ(core::client::PreviewSourceGeometry({6000, 4000}), *frame->snapshot.currentFrame->sourceGeometry);
    ASSERT_TRUE(frame->snapshot.currentFrame->analysis->hardClippingMap.has_value());
    const core::client::PreviewHardClippingMap& hardClippingMap =
        *frame->snapshot.currentFrame->analysis->hardClippingMap;
    EXPECT_EQ(2U, hardClippingMap.width());
    EXPECT_EQ(1U, hardClippingMap.height());
    EXPECT_EQ(core::client::PreviewHardClippingClass::Shadow, hardClippingMap.classificationAt(0, 0));
    EXPECT_EQ(core::client::PreviewHardClippingClass::Highlight, hardClippingMap.classificationAt(1, 0));
    const core::develop::ClippingSummary projected =
        toDevelopClipping(frame->snapshot.currentFrame->analysis->clipping);
    EXPECT_EQ(1U, projected.shadowPixelCount);
    EXPECT_EQ(1U, projected.highlightPixelCount);
    EXPECT_EQ(2U, projected.pixelCount);
    EXPECT_EQ(2U, projected.nearShadowPixelCount);
    EXPECT_EQ(1U, projected.nearHighlightPixelCount);
    EXPECT_LT(started->sequence.value, frame->sequence.value);
    EXPECT_LT(frame->sequence.value, terminal->sequence.value);
}

TEST(QtPreviewPresentationEventAdapterTest, PublishesBoundedDetailSeparatelyFromCurrentFrame)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const QString sourcePath = QDir(directory.path()).filePath(QStringLiteral("detail.jpg"));
    const QString catalogPath = QDir(directory.path()).filePath(QStringLiteral("detail.flexraw-catalog"));
    ASSERT_TRUE(writeSourceFile(sourcePath));
    core::orchestration::PreviewOrchestrator previewOrchestrator(std::make_unique<PresentationPreviewPipeline>());
    core::orchestration::CatalogOrchestrator catalogOrchestrator;
    ASSERT_TRUE(catalogOrchestrator.openCatalog(catalogPath).hasValue());
    core::orchestration::EditorOrchestrator editor(previewOrchestrator, catalogOrchestrator);
    QtPreviewPresentationEventAdapter adapter(editor);
    std::vector<core::client::PreviewPresentationEvent> events;
    const auto subscription = adapter.subscribeToPreviewPresentation(
        [&events](const core::client::PreviewPresentationEvent& event) { events.push_back(event); });
    ASSERT_TRUE(subscription.hasValue());
    const core::catalog::CatalogEntry entry{
        {sourcePath, QStringLiteral("jpg"), QStringLiteral("detail.jpg"), core::types::SupportedFileKind::RasterImage},
        core::types::FileScanStatus::Ready,
    };

    ASSERT_TRUE(editor.activatePhoto(entry, QSize{640, 480}).hasValue());
    ASSERT_TRUE(waitForCondition([&events] {
        return std::any_of(events.cbegin(), events.cend(), [](const auto& event) {
            return event.terminal.has_value() && event.terminal->state == core::client::PreviewTerminalState::Completed;
        });
    }));
    const auto currentFrame = std::find_if(events.cbegin(), events.cend(), [](const auto& event) {
        return event.frameUpdated && event.snapshot.currentFrame.has_value();
    });
    ASSERT_NE(events.cend(), currentFrame);
    const core::client::PreviewFrameSnapshot original = *currentFrame->snapshot.currentFrame;

    const core::client::PreviewDetailResult started =
        editor.setPreviewDetail({true, original.requestId, {25, 40, 2, 1}});
    ASSERT_TRUE(started.hasValue());
    ASSERT_TRUE(started.value().activeRequestId.has_value());
    const core::client::PreviewRequestId detailRequestId = *started.value().activeRequestId;
    ASSERT_TRUE(waitForCondition([&events, detailRequestId] {
        return std::any_of(events.cbegin(), events.cend(), [detailRequestId](const auto& event) {
            return event.detail.has_value() && event.detail->terminal.has_value() &&
                   event.detail->terminal->requestId == detailRequestId;
        });
    }));

    const auto detailFrame = std::find_if(events.cbegin(), events.cend(), [detailRequestId](const auto& event) {
        return event.detail.has_value() && event.detail->frameUpdated && event.snapshot.detail.frame.has_value() &&
               event.snapshot.detail.frame->requestId == detailRequestId;
    });
    ASSERT_NE(events.cend(), detailFrame);
    EXPECT_EQ(original.requestId, detailFrame->snapshot.detail.frame->sourceFrameRequestId);
    EXPECT_EQ(core::client::PreviewSourceRegion({25, 40, 2, 1}), detailFrame->snapshot.detail.frame->region);
    EXPECT_EQ(2U, detailFrame->snapshot.detail.frame->frame.width());
    EXPECT_EQ(1U, detailFrame->snapshot.detail.frame->frame.height());
    ASSERT_TRUE(detailFrame->snapshot.currentFrame.has_value());
    EXPECT_EQ(original.requestId, detailFrame->snapshot.currentFrame->requestId);
    EXPECT_FALSE(detailFrame->frameUpdated);
}

TEST(QtPreviewPresentationEventAdapterTest, OmitsUncomputedInteractiveAnalysisAndRestoresFinalAnalysis)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const QString sourcePath = QDir(directory.path()).filePath(QStringLiteral("interactive.jpg"));
    const QString catalogPath = QDir(directory.path()).filePath(QStringLiteral("interactive.flexraw-catalog"));
    ASSERT_TRUE(writeSourceFile(sourcePath));
    core::orchestration::PreviewOrchestrator previewOrchestrator(std::make_unique<PresentationPreviewPipeline>());
    core::orchestration::CatalogOrchestrator catalogOrchestrator;
    ASSERT_TRUE(catalogOrchestrator.openCatalog(catalogPath).hasValue());
    core::orchestration::EditorOrchestrator editorOrchestrator(previewOrchestrator, catalogOrchestrator);
    QtPreviewPresentationEventAdapter adapter(editorOrchestrator);
    std::vector<core::client::PreviewPresentationEvent> events;
    const core::client::PreviewPresentationSubscriptionResult subscription = adapter.subscribeToPreviewPresentation(
        [&events](const core::client::PreviewPresentationEvent& event) { events.push_back(event); });
    ASSERT_TRUE(subscription.hasValue());
    const core::catalog::CatalogEntry entry{
        {sourcePath,
         QStringLiteral("jpg"),
         QStringLiteral("interactive.jpg"),
         core::types::SupportedFileKind::RasterImage},
        core::types::FileScanStatus::Ready,
    };

    ASSERT_TRUE(editorOrchestrator.activatePhoto(entry, QSize{640, 480}).hasValue());
    ASSERT_TRUE(waitForCondition([&events] {
        return std::any_of(events.cbegin(), events.cend(), [](const auto& event) {
            return event.terminal.has_value() && event.terminal->state == core::client::PreviewTerminalState::Completed;
        });
    }));
    editorOrchestrator.beginEdit();
    core::types::DevelopParams params;
    params.exposureEv = 0.25F;
    ASSERT_TRUE(editorOrchestrator.updateDevelopParams(params, QSize{640, 480}));
    ASSERT_TRUE(waitForCondition([&events] {
        return std::any_of(events.cbegin(), events.cend(), [](const auto& event) {
            return event.frameUpdated && event.snapshot.currentFrame.has_value() &&
                   event.snapshot.currentFrame->mode == core::client::PreviewPresentationMode::Interactive;
        });
    }));

    const auto interactiveFrame = std::find_if(events.cbegin(), events.cend(), [](const auto& event) {
        return event.frameUpdated && event.snapshot.currentFrame.has_value() &&
               event.snapshot.currentFrame->mode == core::client::PreviewPresentationMode::Interactive;
    });
    ASSERT_NE(events.cend(), interactiveFrame);
    EXPECT_FALSE(interactiveFrame->snapshot.currentFrame->analysis.has_value());
    const std::uint64_t interactiveSequence = interactiveFrame->snapshot.previewSequence.value;

    editorOrchestrator.endEdit();
    ASSERT_TRUE(waitForCondition([&events, interactiveSequence] {
        return std::any_of(events.cbegin(), events.cend(), [interactiveSequence](const auto& event) {
            return event.frameUpdated && event.snapshot.currentFrame.has_value() &&
                   event.snapshot.previewSequence.value > interactiveSequence &&
                   event.snapshot.currentFrame->mode == core::client::PreviewPresentationMode::Final &&
                   event.snapshot.currentFrame->analysis.has_value();
        });
    }));
    const auto finalFrame = std::find_if(events.crbegin(), events.crend(), [interactiveSequence](const auto& event) {
        return event.frameUpdated && event.snapshot.currentFrame.has_value() &&
               event.snapshot.previewSequence.value > interactiveSequence &&
               event.snapshot.currentFrame->mode == core::client::PreviewPresentationMode::Final;
    });
    ASSERT_NE(events.crend(), finalFrame);
    ASSERT_TRUE(finalFrame->snapshot.currentFrame->analysis.has_value());
    EXPECT_TRUE(finalFrame->snapshot.currentFrame->analysis->hardClippingMap.has_value());
}

TEST(QtPreviewPresentationEventAdapterTest, RemovesFramesAcrossResizeAndDevelopGenerations)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const QString sourcePath = QDir(directory.path()).filePath(QStringLiteral("generation.jpg"));
    const QString catalogPath = QDir(directory.path()).filePath(QStringLiteral("generation.flexraw-catalog"));
    ASSERT_TRUE(writeSourceFile(sourcePath));
    core::orchestration::PreviewOrchestrator previewOrchestrator(std::make_unique<PresentationPreviewPipeline>());
    core::orchestration::CatalogOrchestrator catalogOrchestrator;
    ASSERT_TRUE(catalogOrchestrator.openCatalog(catalogPath).hasValue());
    core::orchestration::EditorOrchestrator editorOrchestrator(previewOrchestrator, catalogOrchestrator);
    QtPreviewPresentationEventAdapter adapter(editorOrchestrator);
    std::vector<core::client::PreviewPresentationEvent> events;
    const core::client::PreviewPresentationSubscriptionResult subscription = adapter.subscribeToPreviewPresentation(
        [&events](const core::client::PreviewPresentationEvent& event) { events.push_back(event); });
    ASSERT_TRUE(subscription.hasValue());
    const core::catalog::CatalogEntry entry{
        {sourcePath,
         QStringLiteral("jpg"),
         QStringLiteral("generation.jpg"),
         core::types::SupportedFileKind::RasterImage},
        core::types::FileScanStatus::Ready,
    };

    ASSERT_TRUE(editorOrchestrator.activatePhoto(entry, QSize{640, 480}).hasValue());
    ASSERT_TRUE(waitForCondition([&events] {
        return std::any_of(events.cbegin(), events.cend(), [](const auto& event) {
            return event.frameUpdated && event.snapshot.currentFrame.has_value();
        });
    }));
    const auto initialFrame = std::find_if(events.crbegin(), events.crend(), [](const auto& event) {
        return event.frameUpdated && event.snapshot.currentFrame.has_value();
    });
    ASSERT_NE(events.crend(), initialFrame);
    ASSERT_TRUE(initialFrame->snapshot.currentFrame->analysis.has_value());
    EXPECT_TRUE(initialFrame->snapshot.currentFrame->analysis->hardClippingMap.has_value());
    const std::uint64_t initialSequence = initialFrame->snapshot.previewSequence.value;
    const std::uint64_t initialRevision = initialFrame->snapshot.developRevision.value;

    ASSERT_TRUE(editorOrchestrator.updatePreviewTargetSize(QSize{800, 600}));
    ASSERT_TRUE(waitForCondition([&events, initialSequence, initialRevision] {
        return std::any_of(events.cbegin(), events.cend(), [initialSequence, initialRevision](const auto& event) {
            return event.snapshot.previewSequence.value > initialSequence &&
                   event.snapshot.developRevision.value == initialRevision && !event.snapshot.currentFrame.has_value();
        });
    }));
    ASSERT_TRUE(waitForCondition([&events, initialSequence] {
        return std::any_of(events.cbegin(), events.cend(), [initialSequence](const auto& event) {
            return event.frameUpdated && event.snapshot.currentFrame.has_value() &&
                   event.snapshot.previewSequence.value > initialSequence;
        });
    }));
    const auto resizedFrame = std::find_if(events.crbegin(), events.crend(), [initialSequence](const auto& event) {
        return event.frameUpdated && event.snapshot.currentFrame.has_value() &&
               event.snapshot.previewSequence.value > initialSequence;
    });
    ASSERT_NE(events.crend(), resizedFrame);
    const std::uint64_t resizedSequence = resizedFrame->snapshot.previewSequence.value;
    const std::uint64_t resizedRevision = resizedFrame->snapshot.developRevision.value;

    core::types::DevelopParams params;
    params.exposureEv = 0.5F;
    ASSERT_TRUE(editorOrchestrator.updateDevelopParams(params, QSize{800, 600}));
    ASSERT_TRUE(waitForCondition([&events, resizedSequence, resizedRevision] {
        return std::any_of(events.cbegin(), events.cend(), [resizedSequence, resizedRevision](const auto& event) {
            return event.snapshot.previewSequence.value > resizedSequence &&
                   event.snapshot.developRevision.value > resizedRevision && !event.snapshot.currentFrame.has_value();
        });
    }));
    ASSERT_TRUE(waitForCondition([&events, resizedSequence, resizedRevision] {
        return std::any_of(events.cbegin(), events.cend(), [resizedSequence, resizedRevision](const auto& event) {
            return event.frameUpdated && event.snapshot.currentFrame.has_value() &&
                   event.snapshot.previewSequence.value > resizedSequence &&
                   event.snapshot.developRevision.value > resizedRevision;
        });
    }));

    for (const core::client::PreviewPresentationEvent& event : events)
    {
        if (event.snapshot.currentFrame.has_value())
        {
            ASSERT_TRUE(event.snapshot.selectedPhotoId.has_value());
            EXPECT_EQ(event.snapshot.currentFrame->photoId, *event.snapshot.selectedPhotoId);
            EXPECT_EQ(event.snapshot.currentFrame->developRevision, event.snapshot.developRevision);
            EXPECT_EQ(event.snapshot.currentFrame->previewSequence, event.snapshot.previewSequence);
        }
    }
}

TEST(QtPreviewPresentationEventAdapterTest, CancelsExactlyOnceAndKeepsSameGenerationFrame)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const QString sourcePath = QDir(directory.path()).filePath(QStringLiteral("cancel.cr3"));
    const QString catalogPath = QDir(directory.path()).filePath(QStringLiteral("cancel.flexraw-catalog"));
    ASSERT_TRUE(writeSourceFile(sourcePath));
    const auto probe = std::make_shared<ProgressiveCancellationProbe>();
    core::orchestration::PreviewOrchestrator previewOrchestrator(
        std::make_unique<ProgressiveCancellationPipeline>(probe));
    core::orchestration::CatalogOrchestrator catalogOrchestrator;
    ASSERT_TRUE(catalogOrchestrator.openCatalog(catalogPath).hasValue());
    core::orchestration::EditorOrchestrator editorOrchestrator(previewOrchestrator, catalogOrchestrator);
    QtPreviewPresentationEventAdapter adapter(editorOrchestrator);
    std::vector<core::client::PreviewPresentationEvent> events;
    const core::client::PreviewPresentationSubscriptionResult subscription = adapter.subscribeToPreviewPresentation(
        [&events](const core::client::PreviewPresentationEvent& event) { events.push_back(event); });
    ASSERT_TRUE(subscription.hasValue());
    const core::catalog::CatalogEntry entry{
        {sourcePath, QStringLiteral("cr3"), QStringLiteral("cancel.cr3"), core::types::SupportedFileKind::Raw},
        core::types::FileScanStatus::Ready,
    };

    ASSERT_TRUE(editorOrchestrator.activatePhoto(entry, QSize{640, 480}).hasValue());
    ASSERT_TRUE(waitForCondition([&events] {
        return std::any_of(events.cbegin(), events.cend(), [](const auto& event) {
            return event.frameUpdated && event.snapshot.currentFrame.has_value();
        });
    }));
    ASSERT_TRUE(probe->standardStarted.tryAcquire(1, 5000));
    const auto frame = std::find_if(events.crbegin(), events.crend(), [](const auto& event) {
        return event.frameUpdated && event.snapshot.currentFrame.has_value();
    });
    ASSERT_NE(events.crend(), frame);
    ASSERT_TRUE(frame->snapshot.activeRequestId.has_value());
    const core::client::PreviewRequestId requestId = *frame->snapshot.activeRequestId;
    const core::client::PreviewSequence generation = frame->snapshot.previewSequence;

    core::client::IPreviewPresentationClient& previewClient = editorOrchestrator;
    ASSERT_TRUE(previewClient.cancelPreviewRequest(requestId).hasValue());
    ASSERT_TRUE(probe->cancellationObserved.tryAcquire(1, 5000));
    ASSERT_TRUE(waitForCondition([&events, requestId] {
        return std::any_of(events.cbegin(), events.cend(), [requestId](const auto& event) {
            return event.terminal.has_value() && event.terminal->requestId == requestId &&
                   event.terminal->state == core::client::PreviewTerminalState::Cancelled;
        });
    }));
    QCoreApplication::processEvents(QEventLoop::AllEvents, 50);

    const auto cancelledCount = std::count_if(events.cbegin(), events.cend(), [requestId](const auto& event) {
        return event.terminal.has_value() && event.terminal->requestId == requestId &&
               event.terminal->state == core::client::PreviewTerminalState::Cancelled;
    });
    const auto unexpectedTerminalCount = std::count_if(events.cbegin(), events.cend(), [requestId](const auto& event) {
        return event.terminal.has_value() && event.terminal->requestId == requestId &&
               event.terminal->state != core::client::PreviewTerminalState::Cancelled;
    });
    const auto cancelledEvent = std::find_if(events.crbegin(), events.crend(), [requestId](const auto& event) {
        return event.terminal.has_value() && event.terminal->requestId == requestId;
    });
    ASSERT_NE(events.crend(), cancelledEvent);
    EXPECT_EQ(1, cancelledCount);
    EXPECT_EQ(0, unexpectedTerminalCount);
    EXPECT_EQ(1, std::count_if(events.cbegin(), events.cend(), [](const auto& event) { return event.frameUpdated; }));
    EXPECT_TRUE(
        std::none_of(events.cbegin(), events.cend(), [](const auto& event) { return event.warning.has_value(); }));
    EXPECT_FALSE(cancelledEvent->snapshot.activeRequestId.has_value());
    ASSERT_TRUE(cancelledEvent->snapshot.currentFrame.has_value());
    EXPECT_EQ(generation, cancelledEvent->snapshot.previewSequence);
    EXPECT_EQ(generation, cancelledEvent->snapshot.currentFrame->previewSequence);
    EXPECT_FALSE(probe->timedOut.load(std::memory_order_acquire));
}

TEST(QtPreviewPresentationEventAdapterTest, KeepsValidFrameWhenLaterTierProjectionFails)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const QString sourcePath = QDir(directory.path()).filePath(QStringLiteral("projection.cr3"));
    const QString catalogPath = QDir(directory.path()).filePath(QStringLiteral("projection.flexraw-catalog"));
    ASSERT_TRUE(writeSourceFile(sourcePath));
    core::orchestration::PreviewOrchestrator previewOrchestrator(
        std::make_unique<ProjectionFailureAfterFramePipeline>());
    core::orchestration::CatalogOrchestrator catalogOrchestrator;
    ASSERT_TRUE(catalogOrchestrator.openCatalog(catalogPath).hasValue());
    core::orchestration::EditorOrchestrator editorOrchestrator(previewOrchestrator, catalogOrchestrator);
    QtPreviewPresentationEventAdapter adapter(editorOrchestrator);
    std::vector<core::client::PreviewPresentationEvent> events;
    const core::client::PreviewPresentationSubscriptionResult subscription = adapter.subscribeToPreviewPresentation(
        [&events](const core::client::PreviewPresentationEvent& event) { events.push_back(event); });
    ASSERT_TRUE(subscription.hasValue());
    const core::catalog::CatalogEntry entry{
        {sourcePath, QStringLiteral("cr3"), QStringLiteral("projection.cr3"), core::types::SupportedFileKind::Raw},
        core::types::FileScanStatus::Ready,
    };

    ASSERT_TRUE(editorOrchestrator.activatePhoto(entry, QSize{640, 480}).hasValue());
    ASSERT_TRUE(waitForCondition([&events] {
        return std::any_of(events.cbegin(), events.cend(), [](const auto& event) {
            return event.terminal.has_value() && event.terminal->state == core::client::PreviewTerminalState::Completed;
        });
    }));

    EXPECT_EQ(1, std::count_if(events.cbegin(), events.cend(), [](const auto& event) { return event.frameUpdated; }));
    EXPECT_EQ(1, std::count_if(events.cbegin(), events.cend(), [](const auto& event) {
                  return event.warning.has_value() &&
                         event.warning->error.code == core::client::ClientErrorCode::Unknown;
              }));
    EXPECT_EQ(1, std::count_if(events.cbegin(), events.cend(), [](const auto& event) {
                  return event.terminal.has_value() &&
                         event.terminal->state == core::client::PreviewTerminalState::Completed;
              }));
    EXPECT_EQ(0, std::count_if(events.cbegin(), events.cend(), [](const auto& event) {
                  return event.terminal.has_value() &&
                         event.terminal->state == core::client::PreviewTerminalState::Failed;
              }));
    const auto terminal =
        std::find_if(events.crbegin(), events.crend(), [](const auto& event) { return event.terminal.has_value(); });
    ASSERT_NE(events.crend(), terminal);
    ASSERT_TRUE(terminal->snapshot.currentFrame.has_value());
    EXPECT_EQ(core::client::PreviewFrameTier::Thumbnail, terminal->snapshot.currentFrame->tier);
    EXPECT_EQ(terminal->snapshot.previewSequence, terminal->snapshot.currentFrame->previewSequence);
}

TEST(QtPreviewPresentationEventAdapterTest, UnsubscribeAndDestructionSuppressQueuedCallbacks)
{
    core::orchestration::PreviewOrchestrator previewOrchestrator(std::make_unique<PresentationPreviewPipeline>());
    core::orchestration::CatalogOrchestrator catalogOrchestrator;
    core::orchestration::EditorOrchestrator editorOrchestrator(previewOrchestrator, catalogOrchestrator);
    auto adapter = std::make_unique<QtPreviewPresentationEventAdapter>(editorOrchestrator);
    std::vector<core::client::PreviewPresentationEvent> events;
    const core::client::PreviewPresentationSubscriptionResult subscription = adapter->subscribeToPreviewPresentation(
        [&events](const core::client::PreviewPresentationEvent& event) { events.push_back(event); });
    ASSERT_TRUE(subscription.hasValue());
    core::client::PreviewPresentationSubscriptionHandle handle = subscription.value();

    handle->unsubscribe();
    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    EXPECT_TRUE(events.empty());
    EXPECT_FALSE(handle->isActive());

    const core::client::PreviewPresentationSubscriptionResult outliving = adapter->subscribeToPreviewPresentation(
        [&events](const core::client::PreviewPresentationEvent& event) { events.push_back(event); });
    ASSERT_TRUE(outliving.hasValue());
    core::client::PreviewPresentationSubscriptionHandle outlivingHandle = outliving.value();
    adapter.reset();
    EXPECT_FALSE(outlivingHandle->isActive());
    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    EXPECT_TRUE(events.empty());
}

class CapturedFramePipeline final : public core::orchestration::IPreviewPipeline
{
public:
    // 목적: 검증된 RAW-shaped source와 exact region을 갖는 deterministic frame 제공
    // 입력: Core가 캡처한 request/tier
    // 출력: resampling 없이 identity/projection 전달을 검증하는 작은 image
    core::orchestration::PreviewPipelineResult render(const core::orchestration::PreviewRequest& request,
                                                      core::orchestration::PreviewTier,
                                                      const core::types::CancellationToken&) override
    {
        ++renderCount;
        const auto size = core::geometry::resolveRightAngleOutputSize(640, 480, request.params.rightAngleRotation);
        const auto plan =
            core::geometry::resolveGeometryPlan(size.value().width, size.value().height, request.params.crop, 0);
        const auto region = plan.value().developRegion;
        const auto detail = request.detailRegion;
        core::orchestration::PreviewPipelineFrame frame;
        frame.image = QImage(detail ? static_cast<int>(detail->width) : 2,
                             detail ? static_cast<int>(detail->height) : 2,
                             QImage::Format_RGBA8888);
        frame.image.fill(Qt::green);
        frame.sourceSize = QSize{static_cast<int>(region.width), static_cast<int>(region.height)};
        frame.editableSourceGeometry = core::orchestration::PreviewEditableSourceGeometry{
            {640, 480}, 1, request.params.rightAngleRotation, size.value(), region};
        if (detail)
        {
            frame.editableSourceGeometry->frameRegion = {
                region.x + detail->x, region.y + detail->y, detail->width, detail->height};
        }
        frame.sourceBinding = request.sourceReadContext ? request.sourceReadContext->binding : std::nullopt;
        return core::orchestration::PreviewPipelineResult::success(std::move(frame));
    }

    std::atomic_int renderCount{0};
};

class CapturedPreviewAdapterTest : public ::testing::Test
{
protected:
    // 목적: 실제 source verification을 거친 Editor와 테스트 전용 mask consumer 조립
    // 입력: 없음
    // 출력: normal Final을 관찰하는 Adapter와 event collection
    void SetUp() override
    {
        ASSERT_TRUE(directory.isValid());
        sourcePath = QDir(directory.path()).filePath(QStringLiteral("captured.ARW"));
        ASSERT_TRUE(writeSourceFile(sourcePath));
        ASSERT_TRUE(catalog.openCatalog(QDir(directory.path()).filePath(QStringLiteral("captured.db"))).hasValue());
        const auto registered = catalog.registerPhoto(
            {{sourcePath, QStringLiteral("arw"), QStringLiteral("captured.ARW"), core::types::SupportedFileKind::Raw},
             core::types::FileScanStatus::Ready});
        ASSERT_TRUE(registered.hasValue());
        photoId = registered.value();
        ASSERT_TRUE(waitForCondition([&] {
            const auto resolved = catalog.resolvePhoto(photoId);
            return resolved.hasValue() && core::types::hasSourceContentHash(resolved.value().photo.fingerprint);
        }));
        auto owned = std::make_unique<CapturedFramePipeline>();
        pipeline = owned.get();
        preview = std::make_unique<core::orchestration::PreviewOrchestrator>(std::move(owned));
        editor = std::make_unique<core::orchestration::EditorOrchestrator>(
            *preview, catalog, core::client::EditorPersistenceMode::ExplicitOnly, nullptr, true);
        adapter = std::make_unique<QtPreviewPresentationEventAdapter>(*editor);
        const auto subscribed =
            adapter->subscribeToPreviewPresentation([this](const auto& event) { events.push_back(event); });
        ASSERT_TRUE(subscribed.hasValue());
        subscription = subscribed.value();
        ASSERT_TRUE(editor->selectCatalogPhoto(photoId, QSize{640, 480}).hasValue());
        ASSERT_TRUE(waitForFinal());
    }

    // 목적: 뒤늦은 signal과 event callback보다 test-owned state를 오래 유지
    // 입력: 없음
    // 출력: subscription과 모든 asynchronous owner 종료
    void TearDown() override
    {
        subscription->unsubscribe();
        adapter.reset();
        editor.reset();
        preview.reset();
    }

    // 목적: 현재 content에 속한 Normal Final과 processing 종료 대기
    // 입력: 없음
    // 출력: current metadata가 Editor와 일치하면 true
    bool waitForFinal()
    {
        return waitForCondition([&] {
            return !events.empty() && events.back().snapshot.currentFrame &&
                   events.back().snapshot.currentFrame->capturedContext &&
                   events.back().snapshot.currentFrame->capturedContext->contentRevision ==
                       editor->editorSnapshot().contentRevision &&
                   events.back().snapshot.sourceBindingToken == editor->previewSourceBindingToken() &&
                   !events.back().snapshot.activeRequestId;
        });
    }

    // 목적: 독립 tool의 Final과 processing 종료 대기
    // 입력: 없음
    // 출력: frame이 active draft와 일치하면 true
    bool waitForTool()
    {
        return waitForCondition([&] {
            const auto current = editor->editorSnapshot();
            const auto draft = current.localMaskDraft && !current.localMaskDraft->invalidated
                                   ? std::optional{core::client::PreviewDraftIdentity{
                                         current.localMaskDraft->sessionId, current.localMaskDraft->draftRevision}}
                                   : std::nullopt;
            return !events.empty() && events.back().snapshot.editableSource.frame &&
                   !events.back().snapshot.editableSource.activeRequestId &&
                   events.back().snapshot.editableSource.frame->capturedContext.contentRevision ==
                       current.contentRevision &&
                   events.back().snapshot.editableSource.frame->capturedContext.draftIdentity == draft;
        });
    }

    QTemporaryDir directory;
    QString sourcePath;
    core::types::PhotoId photoId;
    core::orchestration::CatalogOrchestrator catalog;
    CapturedFramePipeline* pipeline{nullptr};
    std::unique_ptr<core::orchestration::PreviewOrchestrator> preview;
    std::unique_ptr<core::orchestration::EditorOrchestrator> editor;
    std::unique_ptr<QtPreviewPresentationEventAdapter> adapter;
    core::client::PreviewPresentationSubscriptionHandle subscription;
    std::vector<core::client::PreviewPresentationEvent> events;
};

TEST_F(CapturedPreviewAdapterTest, PublishesCapturedPendingAndFinalProjectionWithoutDuplicateTerminals)
{
    using Role = core::client::PreviewFrameRole;
    const auto parent = editor->previewExactDetailParent(Role::Normal);
    ASSERT_TRUE(parent);
    const auto& frame = *events.back().snapshot.currentFrame;
    EXPECT_EQ(frame.capturedContext, parent->context);
    EXPECT_EQ(frame.frameProjection, parent->projection);
    EXPECT_EQ(events.back().snapshot.contentRevision, parent->context.contentRevision);
    EXPECT_EQ(events.back().snapshot.sourceBindingToken, parent->context.sourceBindingToken);
    const auto started = std::find_if(events.begin(), events.end(), [&](const auto& event) {
        return event.requestStarted && event.snapshot.activeCapturedContext == parent->context;
    });
    ASSERT_NE(started, events.end());
    EXPECT_EQ(started->snapshot.activeRequestId, parent->context.requestId);
    EXPECT_EQ(1, std::count_if(events.begin(), events.end(), [&](const auto& event) {
                  return event.terminal && event.terminal->capturedContext == parent->context;
              }));
    EXPECT_FALSE(events.back().snapshot.activeCapturedContext);
    EXPECT_TRUE(editor->previewExactDetailParent(Role::Normal));

    const auto saved = events.back();
    const auto resubscribed = adapter->subscribeToPreviewPresentation([&](const auto& event) {
        if (event.initial)
        {
            EXPECT_EQ(event.snapshot.currentFrame->capturedContext, saved.snapshot.currentFrame->capturedContext);
        }
    });
    ASSERT_TRUE(resubscribed.hasValue());
    QCoreApplication::processEvents();
}

TEST_F(CapturedPreviewAdapterTest, SharesCompletedBackingAcrossConsumerAttachInBothDirections)
{
    ASSERT_TRUE(editor->setPreviewCropEditing({true}).hasValue());
    ASSERT_TRUE(waitForCondition([&] {
        return events.back().snapshot.cropEditing.fullFrame && !events.back().snapshot.cropEditing.activeRequestId;
    }));
    const auto crop = *events.back().snapshot.cropEditing.fullFrame;
    const auto count = pipeline->renderCount.load();
    ASSERT_TRUE(editor->setPreviewEditableSource({true}).hasValue());
    ASSERT_TRUE(waitForTool());
    EXPECT_EQ(count, pipeline->renderCount.load());
    EXPECT_EQ(crop.capturedContext, events.back().snapshot.editableSource.frame->capturedContext);
    EXPECT_EQ(crop.frameProjection, events.back().snapshot.editableSource.frame->frameProjection);
    ASSERT_TRUE(editor->setPreviewCropEditing({false}).hasValue());
    ASSERT_TRUE(waitForCondition([&] {
        return !events.back().snapshot.cropEditing.enabled && !events.back().snapshot.cropEditing.fullFrame &&
               events.back().snapshot.editableSource.frame;
    }));
    ASSERT_TRUE(editor->setPreviewCropEditing({true}).hasValue());
    ASSERT_TRUE(waitForCondition([&] { return events.back().snapshot.cropEditing.fullFrame.has_value(); }));
    EXPECT_EQ(count, pipeline->renderCount.load());
    EXPECT_EQ(crop.capturedContext, events.back().snapshot.cropEditing.fullFrame->capturedContext);
    ASSERT_TRUE(editor->setPreviewEditableSource({false}).hasValue());
    ASSERT_TRUE(waitForCondition(
        [&] { return !events.back().snapshot.editableSource.frame && events.back().snapshot.cropEditing.fullFrame; }));
}

TEST_F(CapturedPreviewAdapterTest, ExactToolDetailKeepsChildParentAndCanonicalOriginDistinct)
{
    auto params = editor->editorSnapshot().params;
    params.crop = {0.25, 0.25, 0.75, 0.75};
    ASSERT_TRUE(editor->updateDevelopParams({params}).hasValue());
    ASSERT_TRUE(waitForFinal());
    const auto normal = *editor->previewExactDetailParent(core::client::PreviewFrameRole::Normal);
    ASSERT_TRUE(editor->setPreviewDetail({true, {}, {1, 2, 2, 2}, normal}).hasValue());
    ASSERT_TRUE(waitForCondition(
        [&] { return events.back().snapshot.detail.frame && !events.back().snapshot.detail.activeRequestId; }));
    const auto detail = *events.back().snapshot.detail.frame;
    ASSERT_TRUE(detail.frameProjection);
    EXPECT_EQ(detail.exactParent, normal);
    EXPECT_EQ(detail.frameProjection->canonicalRegion, core::types::PixelRect({161, 122, 2, 2}));
    EXPECT_NE(detail.requestId, detail.sourceFrameRequestId);
    EXPECT_EQ(detail.sourceFrameRequestId, normal.context.requestId);
    ASSERT_TRUE(detail.capturedContext);
    EXPECT_EQ(detail.capturedContext->role, core::client::PreviewFrameRole::Detail);

    ASSERT_TRUE(editor->setPreviewEditableSource({true}).hasValue());
    ASSERT_TRUE(waitForTool());
    EXPECT_FALSE(events.back().snapshot.cropEditing.enabled);
    const auto tool = *editor->previewExactDetailParent(core::client::PreviewFrameRole::EditableTool);
    ASSERT_TRUE(editor->setPreviewDetail({true, {}, {638, 478, 2, 2}, tool}).hasValue());
    ASSERT_TRUE(waitForCondition([&] {
        return events.back().snapshot.detail.frame && events.back().snapshot.detail.frame->exactParent == tool &&
               !events.back().snapshot.detail.activeRequestId;
    }));
    EXPECT_EQ(events.back().snapshot.detail.frame->frameProjection->canonicalRegion,
              core::types::PixelRect({638, 478, 2, 2}));
    EXPECT_EQ(events.back().snapshot.detail.frame->region, core::client::PreviewSourceRegion({638, 478, 2, 2}));
    EXPECT_EQ(events.back().snapshot.currentFrame->requestId, normal.context.requestId);
}

TEST_F(CapturedPreviewAdapterTest, RejectsLateTypedTerminalsAndSourceTokensWithoutClearingCurrentFrame)
{
    const auto old = *events.back().snapshot.currentFrame->capturedContext;
    auto params = editor->editorSnapshot().params;
    params.exposureEv = 0.5F;
    ASSERT_TRUE(editor->updateDevelopParams({params}).hasValue());
    ASSERT_TRUE(waitForFinal());
    const auto current = *events.back().snapshot.currentFrame;
    const auto count = events.size();
    for (const auto state : {core::client::PreviewTerminalState::Completed,
                             core::client::PreviewTerminalState::Failed,
                             core::client::PreviewTerminalState::Cancelled})
    {
        emit editor->previewCapturedTerminal(
            {old.requestId, old.photoId, old.contentRevision.develop, old.previewSequence, state, std::nullopt, old});
    }
    emit editor->previewCompleted(old.requestId.value);
    emit editor->previewFailed({old.requestId.value, {}, {}, old.previewSequence.value, {}});
    emit editor->previewCapturedWarning({old.requestId,
                                         old.photoId,
                                         old.contentRevision.develop,
                                         old.previewSequence,
                                         {core::client::ClientErrorCode::Unknown, "Late warning."},
                                         old});
    QCoreApplication::processEvents();
    EXPECT_EQ(count, events.size());
    EXPECT_EQ(events.back().snapshot.currentFrame->capturedContext, current.capturedContext);

    ASSERT_TRUE(editor->clearEditorSelection().hasValue());
    ASSERT_TRUE(editor->selectCatalogPhoto(photoId, QSize{640, 480}).hasValue());
    ASSERT_TRUE(waitForFinal());
    EXPECT_NE(events.back().snapshot.sourceBindingToken, old.sourceBindingToken);
    const auto restored = *events.back().snapshot.currentFrame->capturedContext;
    emit editor->previewCapturedTerminal({old.requestId,
                                          old.photoId,
                                          old.contentRevision.develop,
                                          old.previewSequence,
                                          core::client::PreviewTerminalState::Failed,
                                          std::nullopt,
                                          old});
    QCoreApplication::processEvents();
    EXPECT_EQ(events.back().snapshot.currentFrame->capturedContext, restored);
}

TEST_F(CapturedPreviewAdapterTest, PreservesOwnDraftAndLocalOnlyContentInIndependentToolStream)
{
    ASSERT_TRUE(editor->setPreviewEditableSource({true}).hasValue());
    ASSERT_TRUE(waitForTool());
    const auto original = editor->editorSnapshot();
    const auto projection = original.maskProjection->projectionId;
    const auto begun = editor->beginLocalMaskEdit({{original.photoId, original.contentRevision},
                                                   projection,
                                                   std::nullopt,
                                                   core::client::NewLocalMaskKind::LinearGradient});
    ASSERT_TRUE(begun.hasValue());
    auto draft = *begun.value().localMaskDraft;
    ASSERT_TRUE(editor->updateLocalMaskDraft({draft.sessionId, draft.draftRevision, projection, std::nullopt, 0.7F})
                    .hasValue());
    ASSERT_TRUE(waitForTool());
    const auto snapshot = events.back().snapshot;
    ASSERT_TRUE(snapshot.editableSource.frame);
    EXPECT_FALSE(snapshot.cropEditing.enabled);
    EXPECT_EQ(snapshot.editableSource.frame->capturedContext.draftIdentity, snapshot.draftIdentity);
    EXPECT_EQ(snapshot.editableSource.frame->frameProjection->projectionId, projection);
    draft = *editor->editorSnapshot().localMaskDraft;
    ASSERT_TRUE(
        editor->commitLocalMaskEdit({draft.sessionId, draft.baseContentRevision, draft.draftRevision, projection})
            .hasValue());
    ASSERT_TRUE(waitForFinal());
    ASSERT_TRUE(waitForTool());
    EXPECT_EQ(editor->editorSnapshot().developRevision, original.developRevision);
    EXPECT_NE(events.back().snapshot.contentRevision, original.contentRevision);
    EXPECT_FALSE(events.back().snapshot.draftIdentity);
    EXPECT_EQ(events.back().snapshot.editableSource.frame->capturedContext.contentRevision,
              editor->editorSnapshot().contentRevision);
}

TEST_F(CapturedPreviewAdapterTest, OmitsInvalidPresentProjectionAndPreservesAbsentLegacyMetadata)
{
    const auto current = *events.back().snapshot.currentFrame;
    const auto context = *current.capturedContext;
    core::orchestration::PreviewResult frame;
    frame.requestId = context.requestId.value;
    frame.photo.photoId = {context.photoId.value};
    frame.photo.developRevision = context.contentRevision.develop.value;
    frame.previewSequence = context.previewSequence.value;
    frame.image = QImage(2, 2, QImage::Format_RGBA8888);
    frame.image.fill(Qt::red);
    frame.capturedContext = context;
    frame.frameProjection = core::client::PreviewFrameProjection{0, {640, 480}, {0, 0, 640, 480}};
    const auto count = events.size();
    emit editor->previewUpdated(frame);
    ASSERT_TRUE(waitForCondition([&] { return events.size() > count; }));
    EXPECT_FALSE(events.back().frameUpdated);
    ASSERT_TRUE(events.back().warning);
    EXPECT_EQ(events.back().warning->error.code, core::client::ClientErrorCode::InvalidArgument);
    EXPECT_EQ(events.back().snapshot.currentFrame->frameProjection, current.frameProjection);

    frame.frameProjection.reset();
    emit editor->previewUpdated(frame);
    ASSERT_TRUE(waitForCondition([&] { return events.back().frameUpdated; }));
    EXPECT_FALSE(events.back().snapshot.currentFrame->frameProjection);
    EXPECT_EQ(events.back().snapshot.currentFrame->capturedContext, context);

    frame.capturedContext.reset();
    const auto legacyCount = events.size();
    emit editor->previewUpdated(frame);
    ASSERT_TRUE(waitForCondition([&] { return events.size() > legacyCount; }));
    EXPECT_FALSE(events.back().snapshot.currentFrame->capturedContext);
    EXPECT_FALSE(events.back().snapshot.currentFrame->frameProjection);
    const auto acceptedCount = events.size();
    ++frame.previewSequence;
    emit editor->previewUpdated(frame);
    QCoreApplication::processEvents();
    EXPECT_EQ(events.size(), acceptedCount);
}

TEST_F(CapturedPreviewAdapterTest, RejectsValidShapedDetailWithWrongCanonicalOriginAndKeepsLastFrame)
{
    auto params = editor->editorSnapshot().params;
    params.crop = {0.25, 0.25, 0.75, 0.75};
    ASSERT_TRUE(editor->updateDevelopParams({params}).hasValue());
    ASSERT_TRUE(waitForFinal());
    const auto parent = *editor->previewExactDetailParent(core::client::PreviewFrameRole::Normal);
    ASSERT_TRUE(editor->setPreviewDetail({true, {}, {4, 5, 2, 2}, parent}).hasValue());
    ASSERT_TRUE(waitForCondition(
        [&] { return events.back().snapshot.detail.frame && !events.back().snapshot.detail.activeRequestId; }));
    const auto valid = *events.back().snapshot.detail.frame;
    core::orchestration::PreviewResult result;
    result.requestId = valid.requestId.value;
    result.photo.photoId = {valid.photoId.value};
    result.photo.developRevision = valid.capturedDevelopRevision.value;
    result.previewSequence = valid.capturedPreviewSequence.value;
    result.image = QImage(2, 2, QImage::Format_RGBA8888);
    result.image.fill(Qt::red);
    result.capturedContext = valid.capturedContext;
    result.exactParent = valid.exactParent;
    result.frameProjection = valid.frameProjection;
    ASSERT_TRUE(result.frameProjection);
    for (const auto region : {core::types::PixelRect{0, 0, 2, 2},
                              core::types::PixelRect{165, 125, 2, 2},
                              core::types::PixelRect{164, 125, 3, 2}})
    {
        result.frameProjection->canonicalRegion = region;
        ASSERT_TRUE(core::client::isValidPreviewFrameProjection(*result.frameProjection));
        const auto count = events.size();
        emit editor->previewDetailUpdated(result);
        ASSERT_TRUE(waitForCondition([&] { return events.size() > count; }));
        ASSERT_TRUE(events.back().detail);
        EXPECT_FALSE(events.back().detail->frameUpdated);
        ASSERT_TRUE(events.back().detail->warning);
        EXPECT_EQ(events.back().detail->warning->error.code, core::client::ClientErrorCode::InvalidArgument);
        EXPECT_EQ(events.back().snapshot.detail.frame->frameProjection, valid.frameProjection);
        EXPECT_EQ(events.back().snapshot.detail.frame->capturedContext, valid.capturedContext);
    }
    result.frameProjection = valid.frameProjection;
    result.image = QImage(3, 2, QImage::Format_RGBA8888);
    result.image.fill(Qt::blue);
    const auto count = events.size();
    emit editor->previewDetailUpdated(result);
    ASSERT_TRUE(waitForCondition([&] { return events.size() > count; }));
    EXPECT_EQ(events.back().snapshot.detail.frame->frame.width(), 2U);
}

TEST_F(CapturedPreviewAdapterTest, RejectsAcceptedNormalFrameReplayedWhileReplacementIsPending)
{
    const auto original = *events.back().snapshot.currentFrame;
    core::orchestration::PreviewResult replay;
    replay.requestId = original.requestId.value;
    replay.photo.photoId = {original.photoId.value};
    replay.photo.developRevision = original.developRevision.value;
    replay.previewSequence = original.previewSequence.value;
    replay.image = QImage(2, 2, QImage::Format_RGBA8888);
    replay.image.fill(Qt::red);
    replay.capturedContext = original.capturedContext;
    replay.frameProjection = original.frameProjection;
    const auto firstPendingEvent = events.size();
    ASSERT_TRUE(editor->setPreviewViewport({{800, 600}}).hasValue());
    const auto sequence = editor->previewSequence();
    ASSERT_GT(sequence, original.previewSequence.value);
    EXPECT_EQ(editor->acceptedPreviewContext(core::client::PreviewFrameRole::Normal), original.capturedContext);
    emit editor->previewUpdated(replay);
    QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
    ASSERT_GT(events.size(), firstPendingEvent);
    for (auto index = firstPendingEvent; index < events.size(); ++index)
    {
        EXPECT_GE(events[index].snapshot.previewSequence.value, sequence);
        EXPECT_FALSE(events[index].frameUpdated &&
                     events[index].snapshot.currentFrame->capturedContext == original.capturedContext);
    }
}

TEST_F(CapturedPreviewAdapterTest, SubmissionFailuresEchoRoleContextWithoutErasingAcceptedFrames)
{
    const auto original = *events.back().snapshot.currentFrame;
    using Role = core::client::PreviewFrameRole;
    for (const auto role : {Role::Normal, Role::Before, Role::EditableTool, Role::Detail})
    {
        auto context = *original.capturedContext;
        context.requestId = {};
        context.role = role;
        const core::client::PreviewTerminal failure{
            std::nullopt,
            context.photoId,
            context.contentRevision.develop,
            context.previewSequence,
            core::client::PreviewTerminalState::Failed,
            core::client::ClientError{core::client::ClientErrorCode::InvalidArgument, "Submission failed."},
            context};
        const auto count = events.size();
        emit editor->previewCapturedTerminal(failure);
        ASSERT_TRUE(waitForCondition([&] { return events.size() > count; }));
        const auto& event = events.back();
        const auto* terminal = role == Role::Normal         ? &event.terminal
                               : role == Role::Before       ? &event.comparison->terminal
                               : role == Role::EditableTool ? &event.editableSource->terminal
                                                            : &event.detail->terminal;
        ASSERT_TRUE(*terminal);
        EXPECT_FALSE((*terminal)->requestId);
        EXPECT_EQ((*terminal)->capturedContext, context);
        ASSERT_TRUE(event.snapshot.currentFrame);
        EXPECT_EQ(event.snapshot.currentFrame->capturedContext, original.capturedContext);
        EXPECT_FALSE(event.snapshot.cropEditing.enabled);
        EXPECT_FALSE(event.snapshot.editableSource.enabled);
    }
}

}  // namespace
}  // namespace flexraw::ui::facade
