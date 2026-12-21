#include <atomic>
#include <limits>
#include <memory>
#include <stdexcept>
#include <utility>
#include <vector>

#include <QColor>
#include <QColorSpace>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QImage>
#include <QSettings>
#include <QTemporaryDir>
#include <QThread>

#include <gtest/gtest.h>

#include "catalog_orchestrator.h"
#include "editor_orchestrator.h"
#include "export_orchestrator.h"
#include "export_pipeline.h"
#include "preview_pipeline.h"
#include "product_runtime.h"
#include "runtime_preview_resources.h"

namespace flexraw::runtime
{
namespace
{
using namespace core::client;

class UnusedExport final : public core::orchestration::IExportPipeline
{
public:
    // 목적: Preview 전용 회귀에서 Export 실행을 명시적으로 거절
    // 입력: 사용하지 않는 Export 요청과 callback
    // 출력: test 전용 Cancelled 오류
    core::orchestration::ExportPipelineResult execute(const core::orchestration::ExportRequest&,
                                                      const core::types::CancellationToken&,
                                                      const core::orchestration::ExportProgressCallback&) const override
    {
        return core::orchestration::ExportPipelineResult::failure(
            {core::types::ErrorCode::Cancelled, QStringLiteral("Unused test Export.")});
    }
};

// 목적: isolated 설정 객체를 resource owner로 전달
// 입력: 임시 INI 경로
// 출력: parent가 없는 root QSettings
std::unique_ptr<QSettings> previewStorage(const QString& path)
{
    return std::make_unique<QSettings>(path, QSettings::IniFormat);
}

// 목적: 기존 Preview lifecycle 회귀의 host 관측값을 2 logical thread로 고정
// 입력: 격리 저장 ownership과 선택적인 launch override
// 출력: 실제 Runtime owner; 기본 Auto CPU는 1이며 저장값은 변경하지 않음
std::unique_ptr<RuntimePreviewResources> previewResources(std::unique_ptr<QSettings> settings,
                                                          RuntimeResourceLaunchOverrides overrides = {})
{
    return std::make_unique<RuntimePreviewResources>(std::move(settings), overrides, false, 2);
}

// 목적: 같은 pool을 사용하는 실제 FilePreviewPipeline과 resource owner 연결
// 입력: resources ownership과 test-owned cache 경로
// 출력: resource client가 실제 Preview에 연결된 ProductRuntime
std::unique_ptr<ProductRuntime> connectPreview(std::unique_ptr<RuntimePreviewResources> resources, const QString& cache)
{
    auto preview = std::make_unique<core::orchestration::FilePreviewPipeline>(cache, resources->computePermitPool());
    auto exporter = std::make_unique<core::orchestration::ExportOrchestrator>(std::make_unique<UnusedExport>(), 1);
    return std::make_unique<ProductRuntime>(
        std::move(resources), std::move(preview), std::move(exporter), EditorPersistenceMode::ExplicitOnly);
}

TEST(RuntimePreviewResourcesTest, RequiresConsumerAndKeepsOtherFieldsConfiguredOnly)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    auto resources = previewResources(previewStorage(directory.filePath("runtime.ini")));
    auto* owner = resources.get();
    ASSERT_TRUE(owner->resourceSettings().hasValue());
    EXPECT_EQ(owner->resourceSettings().value().cpuComputePermitsApplication.state,
              ResourceSettingsApplicationState::ConfiguredOnly);
    auto runtime = connectPreview(std::move(resources), directory.filePath("cache"));
    const auto loaded = runtime->resourceSettingsClient()->resourceSettings();
    ASSERT_TRUE(loaded.hasValue());
    EXPECT_EQ(loaded.value().cpuComputePermitsApplication.appliedValue, 1U);
    EXPECT_EQ(loaded.value().cpuComputePermitsApplication.state, ResourceSettingsApplicationState::Applied);
    EXPECT_EQ(loaded.value().cpuComputePermitsApplication.scopes,
              std::vector<ResourceSettingsScope>{ResourceSettingsScope::DesktopPreview});
    EXPECT_EQ(loaded.value().profileApplication.state, ResourceSettingsApplicationState::ConfiguredOnly);
    EXPECT_EQ(loaded.value().activeRendersApplication.state, ResourceSettingsApplicationState::ConfiguredOnly);
    EXPECT_FALSE(loaded.value().profileApplication.appliedValue);
    EXPECT_FALSE(loaded.value().activeRendersApplication.appliedValue);
    EXPECT_FALSE(QFile::exists(directory.filePath("runtime.ini")));
}

TEST(RuntimePreviewResourcesTest, SaveRestartAndEqualEffectiveCapacityUseActualPool)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const QString path = directory.filePath("runtime.ini");
    RuntimeResourceSettingsChoice choice;
    choice.cpuComputePermits = {ResourceLimitMode::Manual, 4};
    choice.activeRenders = {ResourceLimitMode::Manual, 7};
    choice.profile = RuntimePerformanceProfile::RenderPriority;
    {
        auto runtime = connectPreview(previewResources(previewStorage(path)), directory.filePath("cache"));
        auto* client = runtime->resourceSettingsClient();
        const auto saved = client->saveResourceSettings(choice);
        ASSERT_TRUE(saved.hasValue());
        EXPECT_EQ(saved.value().cpuComputePermitsApplication.appliedValue, 1U);
        EXPECT_EQ(saved.value().cpuComputePermitsApplication.state, ResourceSettingsApplicationState::PendingRestart);
        EXPECT_EQ(saved.value().startupEffectiveChoice, RuntimeResourceSettingsChoice{});
        auto sameCapacity = choice;
        sameCapacity.cpuComputePermits.rememberedManualValue = 1;
        const auto equivalent = client->saveResourceSettings(sameCapacity);
        ASSERT_TRUE(equivalent.hasValue());
        EXPECT_EQ(equivalent.value().cpuComputePermitsApplication.state, ResourceSettingsApplicationState::Applied);
        ASSERT_TRUE(client->saveResourceSettings(choice).hasValue());
    }
    auto runtime = connectPreview(previewResources(previewStorage(path)), directory.filePath("cache2"));
    const auto reopened = runtime->resourceSettingsClient()->resourceSettings();
    ASSERT_TRUE(reopened.hasValue());
    EXPECT_EQ(reopened.value().cpuComputePermitsApplication.appliedValue, 4U);
    EXPECT_EQ(reopened.value().cpuComputePermitsApplication.state, ResourceSettingsApplicationState::Applied);
    EXPECT_EQ(reopened.value().startupEffectiveChoice, choice);
    EXPECT_EQ(reopened.value().savedChoice.activeRenders.rememberedManualValue, 7U);
}

TEST(RuntimePreviewResourcesTest, OverrideMasksSaveAndAutoPreservesRememberedValue)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    RuntimeResourceLaunchOverrides overrides;
    overrides.cpuComputePermits = ResourceLimitChoice{ResourceLimitMode::Manual, 8};
    auto runtime = connectPreview(previewResources(previewStorage(directory.filePath("runtime.ini")), overrides),
                                  directory.filePath("cache"));
    RuntimeResourceSettingsChoice choice;
    choice.cpuComputePermits = {ResourceLimitMode::Auto, std::numeric_limits<std::uint32_t>::max()};
    const auto saved = runtime->resourceSettingsClient()->saveResourceSettings(choice);
    ASSERT_TRUE(saved.hasValue());
    EXPECT_EQ(saved.value().savedChoice, choice);
    EXPECT_EQ(saved.value().cpuComputePermitsApplication.appliedValue, 8U);
    EXPECT_EQ(saved.value().cpuComputePermitsApplication.state, ResourceSettingsApplicationState::Applied);
    EXPECT_EQ(saved.value().effectiveSources.cpuComputePermits, ResourceSettingsValueSource::LaunchOverride);
    auto noOverride = connectPreview(previewResources(previewStorage(directory.filePath("runtime.ini"))),
                                     directory.filePath("cache2"));
    const auto automatic = noOverride->resourceSettingsClient()->resourceSettings();
    ASSERT_TRUE(automatic.hasValue());
    EXPECT_EQ(automatic.value().cpuComputePermitsApplication.appliedValue, 1U);
    EXPECT_EQ(automatic.value().savedChoice.cpuComputePermits.rememberedManualValue,
              std::numeric_limits<std::uint32_t>::max());
}

TEST(RuntimePreviewResourcesTest, RejectsUnsupportedExecutionRangeWithoutWriting)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const QString path = directory.filePath("runtime.ini");
    auto runtime = connectPreview(previewResources(previewStorage(path)), directory.filePath("cache"));
    RuntimeResourceSettingsChoice choice;
    choice.cpuComputePermits = {ResourceLimitMode::Manual, std::numeric_limits<std::uint32_t>::max()};
    const auto rejected = runtime->resourceSettingsClient()->saveResourceSettings(choice);
    ASSERT_TRUE(rejected.hasError());
    EXPECT_EQ(rejected.error().code, ResourceSettingsErrorCode::InvalidArgument);
    EXPECT_FALSE(QFile::exists(path));
    RuntimeResourceSettings foundation(previewStorage(path));
    ASSERT_TRUE(foundation.saveResourceSettings(choice).hasValue());
    EXPECT_THROW(RuntimePreviewResources(previewStorage(path)), std::invalid_argument);
    EXPECT_EQ(foundation.resourceSettings().value().savedChoice, choice);
}

TEST(RuntimePreviewResourcesTest, RefusesUnknownStorageVersionWithoutClaimingStartupApplied)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const QString path = directory.filePath("runtime.ini");
    {
        QSettings seed(path, QSettings::IniFormat);
        seed.setValue(QStringLiteral("runtime/resourceSettings/v1"), QStringLiteral("{\"version\":999}"));
        seed.sync();
    }
    EXPECT_THROW(RuntimePreviewResources(previewStorage(path)), std::runtime_error);
    RuntimeResourceSettings foundation(previewStorage(path));
    const auto unchanged = foundation.resourceSettings();
    ASSERT_TRUE(unchanged.hasError());
    EXPECT_EQ(unchanged.error().code, ResourceSettingsErrorCode::UnsupportedVersion);
}

// 목적: 실제 QSettings sync 경로에서 write failure를 주입
// 입력: 사용하지 않는 backend device와 map
// 출력: false
bool refusePreviewSettingsWrite(QIODevice&, const QSettings::SettingsMap&)
{
    return false;
}

// 목적: 비어 있는 test backend 읽기를 허용
// 입력: 사용하지 않는 backend device와 map
// 출력: true
bool readEmptyPreviewSettings(QIODevice&, QSettings::SettingsMap&)
{
    return true;
}

TEST(RuntimePreviewResourcesTest, WriteFailurePreservesAppliedAndSavedState)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const auto format =
        QSettings::registerFormat("preview-resource-fault", readEmptyPreviewSettings, refusePreviewSettingsWrite);
    auto resources = previewResources(std::make_unique<QSettings>(directory.filePath("fault.ini"), format));
    auto runtime = connectPreview(std::move(resources), directory.filePath("cache"));
    auto* client = runtime->resourceSettingsClient();
    const auto before = client->resourceSettings();
    ASSERT_TRUE(before.hasValue());
    auto changed = before.value().savedChoice;
    changed.cpuComputePermits = {ResourceLimitMode::Manual, 4};
    const auto failed = client->saveResourceSettings(changed);
    ASSERT_TRUE(failed.hasError());
    EXPECT_EQ(failed.error().code, ResourceSettingsErrorCode::WriteFailed);
    const auto after = client->resourceSettings();
    ASSERT_TRUE(after.hasValue());
    EXPECT_EQ(after.value().savedChoice, before.value().savedChoice);
    EXPECT_EQ(after.value().cpuComputePermitsApplication.state, ResourceSettingsApplicationState::Applied);
    EXPECT_EQ(after.value().cpuComputePermitsApplication.appliedValue, 1U);
}

struct PreviewDrainObservation
{
    std::atomic<bool> entered{false}, released{false};
    std::atomic<int> destructorCapacity{0};
};

class DrainPreview final : public core::orchestration::IPreviewPipeline
{
public:
    // 목적: Runtime 실제 worker가 소유하는 pool의 취소/파괴 순서를 관측
    // 입력: Runtime-owned pool과 test가 보존할 관측 상태
    // 출력: cancellation까지 lease를 보유하는 pipeline
    DrainPreview(core::orchestration::ComputePermitPool& pool, std::shared_ptr<PreviewDrainObservation> observed)
        : m_pool(pool), m_observed(std::move(observed))
    {}

    // 목적: pipeline destructor 시점에도 pool 참조가 유효한지 검사
    // 입력: 없음
    // 출력: 실제 capacity를 외부 관측 상태에 기록
    ~DrainPreview() override
    {
        m_observed->destructorCapacity = m_pool.snapshot().capacity;
    }

    // 목적: worker 실행 중 Runtime 파괴의 협력 취소와 lease 반환 검증
    // 입력: 실제 request/tier/token
    // 출력: lease를 반납한 뒤 Cancelled 결과
    core::orchestration::PreviewPipelineResult render(const core::orchestration::PreviewRequest&,
                                                      core::orchestration::PreviewTier,
                                                      const core::types::CancellationToken& token) override
    {
        auto lease = m_pool.acquireUpTo(4, 1, token);
        m_observed->entered = lease.has_value();
        while (!token.isCancellationRequested())
            QThread::msleep(1);
        lease.reset();
        m_observed->released = m_pool.snapshot().permitsInUse == 0;
        return core::orchestration::PreviewPipelineResult::failure(
            {core::types::ErrorCode::Cancelled, QStringLiteral("Runtime shutdown observed.")});
    }

private:
    core::orchestration::ComputePermitPool& m_pool;
    std::shared_ptr<PreviewDrainObservation> m_observed;
};

TEST(RuntimePreviewResourcesTest, RuntimeDrainsWorkerBeforeDestroyingBorrowedPool)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const QString path = directory.filePath("source.png");
    QImage image(11, 13, QImage::Format_RGBA8888);
    image.fill(Qt::gray);
    ASSERT_TRUE(image.save(path));
    RuntimeResourceLaunchOverrides overrides;
    overrides.cpuComputePermits = ResourceLimitChoice{ResourceLimitMode::Manual, 4};
    auto resources = previewResources(previewStorage(directory.filePath("runtime.ini")), overrides);
    auto observed = std::make_shared<PreviewDrainObservation>();
    auto pipeline = std::make_unique<DrainPreview>(resources->computePermitPool(), observed);
    auto runtime = std::make_unique<ProductRuntime>(
        std::move(resources),
        std::move(pipeline),
        std::make_unique<core::orchestration::ExportOrchestrator>(std::make_unique<UnusedExport>(), 1),
        EditorPersistenceMode::ExplicitOnly);
    auto& catalog = runtime->catalogOrchestrator();
    ASSERT_TRUE(catalog.openCatalog(directory.filePath("catalog.db")).hasValue());
    const core::types::FileDescriptor source{
        path, QStringLiteral("png"), QStringLiteral("source.png"), core::types::SupportedFileKind::RasterImage};
    const auto photo = catalog.registerPhoto({source, core::types::FileScanStatus::Ready});
    ASSERT_TRUE(photo.hasValue());
    ASSERT_TRUE(runtime->editorOrchestrator().selectCatalogPhoto(photo.value(), {20, 20}).hasValue());
    QElapsedTimer timer;
    timer.start();
    while (!observed->entered && timer.elapsed() < 5000)
    {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        QThread::msleep(1);
    }
    ASSERT_TRUE(observed->entered);
    runtime.reset();
    EXPECT_TRUE(observed->released);
    EXPECT_EQ(observed->destructorCapacity, 4);
}

TEST(RuntimePreviewResourcesTest, RealPipelineUsesManualGrantsAndPreservesFinalInteractiveDetailPixels)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const QString sourcePath = directory.filePath("source.png");
    QImage image(513, 1025, QImage::Format_RGBA8888);
    image.setColorSpace(QColorSpace(QColorSpace::SRgb));
    for (int y = 0; y < image.height(); ++y)
        for (int x = 0; x < image.width(); ++x)
            image.setPixelColor(x, y, QColor((x * 13 + y * 7) % 256, (x + y * 3) % 256, (x * 5 + y) % 256));
    ASSERT_TRUE(image.save(sourcePath));
    std::vector<QImage> control;
    for (const int permits : {1, 4, 8})
    {
        SCOPED_TRACE(permits);
        RuntimeResourceLaunchOverrides overrides;
        overrides.cpuComputePermits =
            ResourceLimitChoice{ResourceLimitMode::Manual, static_cast<std::uint32_t>(permits)};
        auto resources =
            previewResources(previewStorage(directory.filePath(QStringLiteral("cpu%1.ini").arg(permits))), overrides);
        auto* owner = resources.get();
        auto preview = std::make_unique<core::orchestration::FilePreviewPipeline>(
            directory.filePath(QStringLiteral("cache%1").arg(permits)), owner->computePermitPool());
        auto* processing = preview.get();
        auto runtime = std::make_unique<ProductRuntime>(
            std::move(resources),
            std::move(preview),
            std::make_unique<core::orchestration::ExportOrchestrator>(std::make_unique<UnusedExport>(), 1),
            EditorPersistenceMode::ExplicitOnly);
        core::orchestration::PreviewRequest request;
        request.source = {sourcePath,
                          QStringLiteral("png"),
                          QStringLiteral("source.png"),
                          core::types::SupportedFileKind::RasterImage};
        request.targetSize = image.size();
        request.params.luminanceNoiseReduction = 0.4F;
        request.params.clarity = 0.3F;
        request.params.sharpeningAmount = 0.6F;
        core::types::CancellationSource cancellation;
        for (int mode = 0; mode < 3; ++mode)
        {
            request.renderMode = mode == 1 ? core::orchestration::PreviewRenderMode::Interactive
                                           : core::orchestration::PreviewRenderMode::Final;
            if (mode == 2)
                request.detailRegion = core::orchestration::PreviewDetailRegion{13, 17, 41, 35};
            const auto result =
                processing->render(request, core::orchestration::PreviewTier::Standard, cancellation.token());
            ASSERT_TRUE(result.hasValue());
            const QImage pixels = result.value().image.convertToFormat(QImage::Format_RGBA8888);
            if (permits == 1)
                control.push_back(pixels);
            else
                EXPECT_EQ(pixels, control[mode]);
            EXPECT_EQ(owner->computePermitPool().snapshot().permitsInUse, 0);
        }
        EXPECT_EQ(owner->computePermitPool().snapshot().permitHighWater, permits);
        EXPECT_EQ(
            runtime->resourceSettingsClient()->resourceSettings().value().cpuComputePermitsApplication.appliedValue,
            static_cast<std::uint32_t>(permits));
    }
}

}  // namespace
}  // namespace flexraw::runtime
