#include <algorithm>
#include <atomic>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <stdexcept>
#include <utility>

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QSemaphore>
#include <QSettings>
#include <QTemporaryDir>
#include <QThread>

#include <gtest/gtest.h>

#include "export_orchestrator.h"
#include "export_pipeline.h"
#include "preview_pipeline.h"
#include "product_runtime.h"
#include "runtime_preview_resources.h"
#include "system_memory_probe.h"

namespace flexraw::runtime
{
namespace
{
using namespace core::client;
namespace operation = core::orchestration;

// 목적: 실제 owner의 queued callback을 처리하며 bounded 완료 조건 관찰
// 입력: 만족할 조건
// 출력: 제한 시간 내 완료 여부
bool awaitLocal(const std::function<bool()>& ready)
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

// 목적: 실제 scheduler가 validation할 고유 file intent 생성
// 입력: source/output을 구분할 번호
// 출력: 실제 filesystem을 사용하지 않는 fake pipeline용 request
operation::ExportFileRequest localFile(int number)
{
    const auto path = QStringLiteral("C:/local-resource-source-%1.jpg").arg(number);
    return {{path, QStringLiteral("jpg"), path, core::types::SupportedFileKind::RasterImage},
            QStringLiteral("C:/local-resource-output-%1.jpg").arg(number),
            {},
            {},
            {}};
}

struct LocalWorkObservation
{
    QSemaphore release;
    std::atomic<int> active{0}, peak{0}, started{0}, prepared{0};
    std::atomic<bool> retainAfterCancel{false};
};

class ReleaseLocalWork
{
public:
    // 목적: assertion 중단 때도 test-owned worker가 정상 반환하도록 보장
    // 입력: worker의 shared 관측 상태
    // 출력: Runtime보다 먼저 파괴되는 release guard
    explicit ReleaseLocalWork(std::shared_ptr<LocalWorkObservation> work) : m_work(std::move(work)) {}

    // 목적: test-owned blocking 작업을 모두 해제
    // 입력: 없음
    // 출력: worker 반환 허용
    ~ReleaseLocalWork()
    {
        m_work->release.release(256);
    }

private:
    std::shared_ptr<LocalWorkObservation> m_work;
};

class ControlledLocalPipeline final : public operation::IExportPipeline
{
public:
    // 목적: 실제 ExportOrchestrator의 물리 worker 실행을 관측
    // 입력: test-owned synchronization 상태
    // 출력: 계산 알고리즘을 대신하지 않는 lifecycle fixture
    explicit ControlledLocalPipeline(std::shared_ptr<LocalWorkObservation> work) : m_work(std::move(work)) {}

    // 목적: file/list/batch 요청별 실제 scheduler의 item 경로 준비
    // 입력: 유효한 fake 요청과 token
    // 출력: 준비된 고유 file item 목록
    operation::ExportPreparationResult prepare(const operation::ExportRequest& request,
                                               const core::types::CancellationToken&) const override
    {
        operation::PreparedExport prepared;
        if (const auto* file = std::get_if<operation::ExportFileRequest>(&request))
            prepared.items.push_back({*file, {}});
        else if (const auto* list = std::get_if<operation::ExportItemListRequest>(&request))
            for (const auto& item : list->items)
                prepared.items.push_back({item, {}});
        else
            for (int i = 0; i < 4; ++i)
                prepared.items.push_back({localFile(i), {}});
        m_work->prepared += static_cast<int>(prepared.items.size());
        return operation::ExportPreparationResult::success(std::move(prepared));
    }

    // 목적: 취소 terminal 이후에도 실제 반환 전 slot을 보유하는 worker 재현
    // 입력: prepared item과 실제 scheduler의 cancellation token
    // 출력: test 해제 뒤 item 결과
    operation::ExportItemResult executeItem(const operation::PreparedExportItem& item,
                                            const core::types::CancellationToken& token) const override
    {
        const int active = ++m_work->active;
        int peak = m_work->peak.load();
        while (peak < active && !m_work->peak.compare_exchange_weak(peak, active))
        {}
        ++m_work->started;
        while (!m_work->release.tryAcquire(1, 5))
            if (token.isCancellationRequested() && !m_work->retainAfterCancel)
                break;
        --m_work->active;
        if (token.isCancellationRequested())
            return {item.request.source.path,
                    item.request.outputPath,
                    false,
                    {core::types::ErrorCode::Cancelled, QStringLiteral("Test work returned after cancellation.")}};
        return {item.request.source.path, item.request.outputPath, true, {}};
    }

    // 목적: item scheduler를 우회하는 fake aggregate 실행을 거절
    // 입력: 사용하지 않는 legacy aggregate 인자
    // 출력: test 전용 오류
    operation::ExportPipelineResult execute(const operation::ExportRequest&,
                                            const core::types::CancellationToken&,
                                            const operation::ExportProgressCallback&) const override
    {
        return operation::ExportPipelineResult::failure(
            {core::types::ErrorCode::InvalidArgument, QStringLiteral("Use prepared test items.")});
    }

private:
    std::shared_ptr<LocalWorkObservation> m_work;
};

class MutableLocalMemory final : public platform::ISystemMemoryProbe
{
public:
    std::atomic<int> availableGiB{-1};

    // 목적: OS 설정 변경 없이 reserve/probe 실패와 회복을 관측
    // 입력: 없음
    // 출력: 설정된 available bytes 또는 probe unavailable
    std::optional<platform::SystemMemorySnapshot> snapshot() const override
    {
        const int available = availableGiB.load();
        if (available < 0)
            return std::nullopt;
        return platform::SystemMemorySnapshot{64ULL << 30, static_cast<std::uint64_t>(available) << 30};
    }
};

// 목적: 같은 resource 시작값을 실제 Export 설정과 Runtime consumer에 연결
// 입력: resource ownership, worker fixture, cache와 기존 admission 설정
// 출력: 실제 Local scope가 연결된 Runtime
std::unique_ptr<ProductRuntime> connectLocal(std::unique_ptr<RuntimePreviewResources> resources,
                                             std::shared_ptr<LocalWorkObservation> work,
                                             const QString& cache,
                                             operation::ExportSchedulingConfiguration configuration = {},
                                             const platform::ISystemMemoryProbe* memory = nullptr)
{
    auto preview = std::make_unique<operation::FilePreviewPipeline>(cache, resources->computePermitPool());
    configuration.localSlotLimit = resources->localExportSlotLimitForStartup();
    auto exporter = std::make_unique<operation::ExportOrchestrator>(
        std::make_unique<ControlledLocalPipeline>(std::move(work)), nullptr, memory, std::move(configuration));
    return std::make_unique<ProductRuntime>(std::move(resources),
                                            std::move(preview),
                                            std::move(exporter),
                                            EditorPersistenceMode::ExplicitOnly,
                                            false,
                                            true);
}

// 목적: 서로 독립적인 CPU/render 시작 override와 INI ownership 생성
// 입력: test-owned 파일과 optional launch override
// 출력: 아직 Export에 연결하지 않은 기존 resource owner
std::unique_ptr<RuntimePreviewResources> localResources(const QString& path,
                                                        RuntimeResourceLaunchOverrides overrides = {})
{
    return std::make_unique<RuntimePreviewResources>(
        std::make_unique<QSettings>(path, QSettings::IniFormat), overrides, false, 8);
}

TEST(RuntimeLocalExportResourcesTest, UsesDetectedAutoAndIndependentScopesOnlyAfterConnection)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    auto resources = localResources(directory.filePath("runtime.ini"));
    ASSERT_TRUE(resources->resourceSettings().hasValue());
    EXPECT_EQ(resources->resourceSettings().value().activeRendersApplication.state,
              ResourceSettingsApplicationState::ConfiguredOnly);
    auto runtime =
        connectLocal(std::move(resources), std::make_shared<LocalWorkObservation>(), directory.filePath("cache"));
    const auto loaded = runtime->resourceSettingsClient()->resourceSettings();
    ASSERT_TRUE(loaded.hasValue());
    EXPECT_EQ(loaded.value().activeRendersApplication.appliedValue, 4U);
    EXPECT_EQ(loaded.value().activeRendersApplication.state, ResourceSettingsApplicationState::Applied);
    EXPECT_EQ(loaded.value().activeRendersApplication.scopes,
              std::vector<ResourceSettingsScope>{ResourceSettingsScope::LocalExport});
    EXPECT_EQ(loaded.value().cpuComputePermitsApplication.appliedValue, 6U);
    EXPECT_EQ(loaded.value().cpuComputePermitsApplication.scopes,
              std::vector<ResourceSettingsScope>{ResourceSettingsScope::DesktopPreview});
    EXPECT_EQ(loaded.value().profileApplication.state, ResourceSettingsApplicationState::ConfiguredOnly);
    EXPECT_FALSE(QFile::exists(directory.filePath("runtime.ini")));
    auto equivalent = loaded.value().savedChoice;
    equivalent.activeRenders = {ResourceLimitMode::Manual, 4};
    const auto sameLimit = runtime->resourceSettingsClient()->saveResourceSettings(equivalent);
    ASSERT_TRUE(sameLimit.hasValue());
    EXPECT_EQ(sameLimit.value().activeRendersApplication.state, ResourceSettingsApplicationState::Applied);
    EXPECT_EQ(sameLimit.value().startupEffectiveChoice, RuntimeResourceSettingsChoice{});
}

// 목적: 실제 QSettings atomic sync의 write failure 주입
// 입력: 사용하지 않는 backend device와 map
// 출력: false
bool refuseLocalSettingsWrite(QIODevice&, const QSettings::SettingsMap&)
{
    return false;
}

// 목적: 빈 isolated test backend의 read 허용
// 입력: 사용하지 않는 backend device와 map
// 출력: true
bool readEmptyLocalSettings(QIODevice&, QSettings::SettingsMap&)
{
    return true;
}

TEST(RuntimeLocalExportResourcesTest, WriteFailureKeepsBothAppliedLimitsAndSavedChoice)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const auto format =
        QSettings::registerFormat("local-resource-write-fault", readEmptyLocalSettings, refuseLocalSettingsWrite);
    auto resources =
        std::make_unique<RuntimePreviewResources>(std::make_unique<QSettings>(directory.filePath("fault.ini"), format),
                                                  RuntimeResourceLaunchOverrides{},
                                                  false,
                                                  8);
    auto runtime =
        connectLocal(std::move(resources), std::make_shared<LocalWorkObservation>(), directory.filePath("cache"));
    auto* client = runtime->resourceSettingsClient();
    const auto before = client->resourceSettings();
    ASSERT_TRUE(before.hasValue());
    auto changed = before.value().savedChoice;
    changed.cpuComputePermits = {ResourceLimitMode::Manual, 8};
    changed.activeRenders = {ResourceLimitMode::Manual, 2};
    const auto failed = client->saveResourceSettings(changed);
    ASSERT_TRUE(failed.hasError());
    EXPECT_EQ(failed.error().code, ResourceSettingsErrorCode::WriteFailed);
    const auto after = client->resourceSettings();
    ASSERT_TRUE(after.hasValue());
    EXPECT_EQ(after.value().savedChoice, before.value().savedChoice);
    EXPECT_EQ(after.value().cpuComputePermitsApplication.appliedValue, 6U);
    EXPECT_EQ(after.value().activeRendersApplication.appliedValue, 4U);
    EXPECT_EQ(after.value().cpuComputePermitsApplication.state, ResourceSettingsApplicationState::Applied);
    EXPECT_EQ(after.value().activeRendersApplication.state, ResourceSettingsApplicationState::Applied);
}

TEST(RuntimeLocalExportResourcesTest, CpuOnlyCompatibilityDoesNotClaimOrValidateLocalExecution)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    auto resources = localResources(directory.filePath("runtime.ini"));
    auto preview =
        std::make_unique<operation::FilePreviewPipeline>(directory.filePath("cache"), resources->computePermitPool());
    auto exporter = std::make_unique<operation::ExportOrchestrator>(
        std::make_unique<ControlledLocalPipeline>(std::make_shared<LocalWorkObservation>()), 2);
    ProductRuntime runtime(
        std::move(resources), std::move(preview), std::move(exporter), EditorPersistenceMode::ExplicitOnly);
    RuntimeResourceSettingsChoice choice;
    choice.activeRenders = {ResourceLimitMode::Manual, std::numeric_limits<std::uint32_t>::max()};
    const auto saved = runtime.resourceSettingsClient()->saveResourceSettings(choice);
    ASSERT_TRUE(saved.hasValue());
    EXPECT_EQ(saved.value().savedChoice, choice);
    EXPECT_EQ(saved.value().activeRendersApplication.state, ResourceSettingsApplicationState::ConfiguredOnly);
    EXPECT_FALSE(saved.value().activeRendersApplication.appliedValue);
    EXPECT_EQ(runtime.exportOrchestrator().configuredLocalSlotLimit(), 2);
}

TEST(RuntimeLocalExportResourcesTest, SavesBothLimitsAtomicallyAndAppliesOnlyAfterRestart)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const auto path = directory.filePath("runtime.ini");
    RuntimeResourceSettingsChoice choice;
    choice.cpuComputePermits = {ResourceLimitMode::Manual, 8};
    choice.activeRenders = {ResourceLimitMode::Manual, 2};
    {
        auto runtime =
            connectLocal(localResources(path), std::make_shared<LocalWorkObservation>(), directory.filePath("cache"));
        const auto saved = runtime->resourceSettingsClient()->saveResourceSettings(choice);
        ASSERT_TRUE(saved.hasValue());
        EXPECT_EQ(saved.value().cpuComputePermitsApplication.appliedValue, 6U);
        EXPECT_EQ(saved.value().activeRendersApplication.appliedValue, 4U);
        EXPECT_EQ(saved.value().activeRendersApplication.state, ResourceSettingsApplicationState::PendingRestart);
        EXPECT_EQ(saved.value().cpuComputePermitsApplication.state, ResourceSettingsApplicationState::PendingRestart);
        EXPECT_EQ(saved.value().startupEffectiveChoice, RuntimeResourceSettingsChoice{});
        EXPECT_EQ(runtime->exportOrchestrator().configuredLocalSlotLimit(), 4);
    }
    auto runtime =
        connectLocal(localResources(path), std::make_shared<LocalWorkObservation>(), directory.filePath("cache2"));
    const auto loaded = runtime->resourceSettingsClient()->resourceSettings();
    ASSERT_TRUE(loaded.hasValue());
    EXPECT_EQ(loaded.value().startupEffectiveChoice, choice);
    EXPECT_EQ(loaded.value().cpuComputePermitsApplication.appliedValue, 8U);
    EXPECT_EQ(loaded.value().activeRendersApplication.appliedValue, 2U);
    EXPECT_EQ(loaded.value().activeRendersApplication.state, ResourceSettingsApplicationState::Applied);
    EXPECT_EQ(runtime->exportOrchestrator().configuredLocalSlotLimit(), 2);
}

TEST(RuntimeLocalExportResourcesTest, OverrideMasksSavedChangeAndAutoKeepsLargeRememberedValue)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const auto path = directory.filePath("runtime.ini");
    RuntimeResourceLaunchOverrides overrides;
    overrides.activeRenders = ResourceLimitChoice{ResourceLimitMode::Manual, 2};
    auto runtime = connectLocal(
        localResources(path, overrides), std::make_shared<LocalWorkObservation>(), directory.filePath("cache"));
    auto choice = runtime->resourceSettingsClient()->resourceSettings().value().savedChoice;
    choice.activeRenders = {ResourceLimitMode::Auto, std::numeric_limits<std::uint32_t>::max()};
    const auto saved = runtime->resourceSettingsClient()->saveResourceSettings(choice);
    ASSERT_TRUE(saved.hasValue());
    EXPECT_EQ(saved.value().savedChoice, choice);
    EXPECT_EQ(saved.value().effectiveSources.activeRenders, ResourceSettingsValueSource::LaunchOverride);
    EXPECT_EQ(saved.value().activeRendersApplication.appliedValue, 2U);
    EXPECT_EQ(saved.value().activeRendersApplication.state, ResourceSettingsApplicationState::Applied);
    auto noOverride =
        connectLocal(localResources(path), std::make_shared<LocalWorkObservation>(), directory.filePath("cache2"));
    const auto normal = noOverride->resourceSettingsClient()->resourceSettings();
    ASSERT_TRUE(normal.hasValue());
    EXPECT_EQ(normal.value().activeRendersApplication.appliedValue, 4U);
    EXPECT_EQ(normal.value().savedChoice, choice);
}

TEST(RuntimeLocalExportResourcesTest, InvalidLocalLimitDoesNotPartiallySaveCpuChoice)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const auto path = directory.filePath("runtime.ini");
    auto runtime =
        connectLocal(localResources(path), std::make_shared<LocalWorkObservation>(), directory.filePath("cache"));
    RuntimeResourceSettingsChoice invalid;
    invalid.cpuComputePermits = {ResourceLimitMode::Manual, 8};
    invalid.activeRenders = {ResourceLimitMode::Manual, std::numeric_limits<std::uint32_t>::max()};
    const auto rejected = runtime->resourceSettingsClient()->saveResourceSettings(invalid);
    ASSERT_TRUE(rejected.hasError());
    EXPECT_EQ(rejected.error().code, ResourceSettingsErrorCode::InvalidArgument);
    EXPECT_EQ(runtime->resourceSettingsClient()->resourceSettings().value().savedChoice,
              RuntimeResourceSettingsChoice{});
    EXPECT_FALSE(QFile::exists(path));
    RuntimeResourceSettings foundation(std::make_unique<QSettings>(path, QSettings::IniFormat));
    ASSERT_TRUE(foundation.saveResourceSettings(invalid).hasValue());
    auto unsupported = localResources(path);
    EXPECT_THROW(unsupported->localExportSlotLimitForStartup(), std::invalid_argument);
}

TEST(RuntimeLocalExportResourcesTest, RejectsMismatchedActualConsumerConfiguration)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    auto resources = localResources(directory.filePath("runtime.ini"));
    auto preview =
        std::make_unique<operation::FilePreviewPipeline>(directory.filePath("cache"), resources->computePermitPool());
    auto exporter = std::make_unique<operation::ExportOrchestrator>(
        std::make_unique<ControlledLocalPipeline>(std::make_shared<LocalWorkObservation>()), 1);
    EXPECT_THROW(ProductRuntime(std::move(resources),
                                std::move(preview),
                                std::move(exporter),
                                EditorPersistenceMode::ExplicitOnly,
                                false,
                                true),
                 std::invalid_argument);
}

TEST(RuntimeLocalExportResourcesTest, BoundsActualWorkersAcrossIndependentRequestsAtOneTwoFour)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    for (const int limit : {1, 2, 4})
    {
        SCOPED_TRACE(limit);
        auto work = std::make_shared<LocalWorkObservation>();
        int completed = 0;
        QObject observer;
        RuntimeResourceLaunchOverrides overrides;
        overrides.activeRenders = ResourceLimitChoice{ResourceLimitMode::Manual, static_cast<std::uint32_t>(limit)};
        auto runtime = connectLocal(localResources(directory.filePath(QStringLiteral("%1.ini").arg(limit)), overrides),
                                    work,
                                    directory.filePath("cache"));
        ReleaseLocalWork cleanup(work);
        QObject::connect(&runtime->exportOrchestrator(),
                         &operation::ExportOrchestrator::exportCompleted,
                         &observer,
                         [&](const auto&) { ++completed; });
        const int total = limit * 2 + 1;
        for (int i = 0; i < total; ++i)
            ASSERT_TRUE(runtime->exportOrchestrator().submitExport(localFile(i)).hasValue());
        ASSERT_TRUE(awaitLocal([&] { return work->active == limit && work->prepared == total; }));
        EXPECT_EQ(work->peak, limit);
        EXPECT_EQ(work->started, limit);
        work->release.release(total);
        ASSERT_TRUE(awaitLocal([&] { return completed == total; }));
        EXPECT_EQ(work->active, 0);
        EXPECT_EQ(work->peak, limit);
    }
}

TEST(RuntimeLocalExportResourcesTest, PreservesPerRequestWorkerLimitBelowGlobalLimit)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    auto work = std::make_shared<LocalWorkObservation>();
    int completed = 0;
    QObject observer;
    auto runtime = connectLocal(localResources(directory.filePath("runtime.ini")), work, directory.filePath("cache"));
    ReleaseLocalWork cleanup(work);
    QObject::connect(&runtime->exportOrchestrator(),
                     &operation::ExportOrchestrator::exportCompleted,
                     &observer,
                     [&](const auto&) { ++completed; });
    operation::ExportBatchRequest request;
    request.inputFolderPath = QStringLiteral("C:/fake-input");
    request.outputFolderPath = QStringLiteral("C:/fake-output");
    request.workerCount = 1;
    ASSERT_TRUE(runtime->exportOrchestrator().submitExport(request).hasValue());
    ASSERT_TRUE(awaitLocal([&] { return work->active == 1 && work->prepared == 4; }));
    work->release.release(4);
    ASSERT_TRUE(awaitLocal([&] { return completed == 1; }));
    EXPECT_EQ(work->peak, 1);
    EXPECT_EQ(runtime->exportOrchestrator().configuredLocalSlotLimit(), 4);
}

TEST(RuntimeLocalExportResourcesTest, CancelTerminalDoesNotReleaseRunningSlotBeforePhysicalReturn)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    auto work = std::make_shared<LocalWorkObservation>();
    work->retainAfterCancel = true;
    int cancelled = 0, completed = 0, admissions = 0;
    QObject observer;
    RuntimeResourceLaunchOverrides overrides;
    overrides.activeRenders = ResourceLimitChoice{ResourceLimitMode::Manual, 1};
    operation::ExportSchedulingConfiguration config;
    config.localAdmissionObserver = [&](const auto&) { ++admissions; };
    auto runtime = connectLocal(
        localResources(directory.filePath("runtime.ini"), overrides), work, directory.filePath("cache"), config);
    ReleaseLocalWork cleanup(work);
    auto& exporter = runtime->exportOrchestrator();
    QObject::connect(&exporter, &operation::ExportOrchestrator::exportCancelled, &observer, [&](auto) { ++cancelled; });
    QObject::connect(
        &exporter, &operation::ExportOrchestrator::exportCompleted, &observer, [&](const auto&) { ++completed; });
    const auto first = exporter.submitExport(localFile(1));
    ASSERT_TRUE(first.hasValue());
    ASSERT_TRUE(awaitLocal([&] { return work->active == 1; }));
    ASSERT_TRUE(exporter.cancelExport(first.value()));
    EXPECT_EQ(cancelled, 1);
    const int before = admissions;
    ASSERT_TRUE(exporter.submitExport(localFile(2)).hasValue());
    ASSERT_TRUE(awaitLocal([&] { return work->prepared == 2 && admissions > before; }));
    EXPECT_EQ(work->active, 1);
    EXPECT_EQ(work->started, 1);
    work->release.release(1);
    ASSERT_TRUE(awaitLocal([&] { return work->started == 2; }));
    EXPECT_EQ(work->peak, 1);
    work->release.release(1);
    ASSERT_TRUE(awaitLocal([&] { return completed == 1; }));
    EXPECT_EQ(cancelled, 1);
    EXPECT_EQ(work->active, 0);
}

TEST(RuntimeLocalExportResourcesTest, AutoTwentyFourStillAdmitsOneUnderMemoryPressure)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    MutableLocalMemory memory;
    memory.availableGiB = 10;
    auto work = std::make_shared<LocalWorkObservation>();
    int completed = 0;
    QObject observer;
    std::optional<operation::ExportLocalAdmissionObservation> last;
    operation::ExportSchedulingConfiguration config;
    config.enforceLocalResourceReserve = true;
    config.reservedLogicalProcessors = 0;
    config.localAdmissionObserver = [&](const auto& value) { last = value; };
    auto resources = std::make_unique<RuntimePreviewResources>(
        std::make_unique<QSettings>(directory.filePath("runtime.ini"), QSettings::IniFormat),
        RuntimeResourceLaunchOverrides{},
        false,
        32);
    auto runtime = connectLocal(std::move(resources), work, directory.filePath("cache"), config, &memory);
    ReleaseLocalWork cleanup(work);
    auto& exporter = runtime->exportOrchestrator();
    QObject::connect(
        &exporter, &operation::ExportOrchestrator::exportCompleted, &observer, [&](const auto&) { ++completed; });
    for (int i = 0; i < 4; ++i)
        ASSERT_TRUE(exporter.submitExport(localFile(i)).hasValue());
    ASSERT_TRUE(awaitLocal([&] {
        return work->prepared == 4 && last && last->localInFlight == 1 && last->nextClaimBytes != 0 && !last->admitted;
    }));
    EXPECT_EQ(last->configuredSlots, 24);
    EXPECT_EQ(work->started, 1);
    EXPECT_EQ(work->peak, 1);
    const auto settings = runtime->resourceSettingsClient()->resourceSettings();
    ASSERT_TRUE(settings.hasValue());
    EXPECT_EQ(settings.value().cpuComputePermitsApplication.appliedValue, 30U);
    EXPECT_EQ(settings.value().activeRendersApplication.appliedValue, 24U);
    EXPECT_EQ(settings.value().activeRendersApplication.state, ResourceSettingsApplicationState::Applied);
    work->release.release(4);
    ASSERT_TRUE(awaitLocal([&] { return completed == 4 && work->active == 0; }));
    EXPECT_EQ(work->peak, 1);
}

TEST(RuntimeLocalExportResourcesTest, CancelledWorkerKeepsItsMemoryClaimWithAnotherSlotFree)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    MutableLocalMemory memory;
    memory.availableGiB = 12;
    auto work = std::make_shared<LocalWorkObservation>();
    work->retainAfterCancel = true;
    RuntimeResourceLaunchOverrides overrides;
    overrides.activeRenders = ResourceLimitChoice{ResourceLimitMode::Manual, 2};
    operation::ExportLocalAdmissionObservation last;
    operation::ExportSchedulingConfiguration config;
    config.enforceLocalResourceReserve = true;
    config.reservedLogicalProcessors = 0;
    config.localAdmissionObserver = [&](const auto& value) { last = value; };
    auto runtime = connectLocal(localResources(directory.filePath("runtime.ini"), overrides),
                                work,
                                directory.filePath("cache"),
                                config,
                                &memory);
    ReleaseLocalWork cleanup(work);
    auto& exporter = runtime->exportOrchestrator();
    const auto first = exporter.submitExport(localFile(1));
    ASSERT_TRUE(first.hasValue());
    ASSERT_TRUE(awaitLocal([&] { return work->active == 1; }));
    ASSERT_TRUE(exporter.cancelExport(first.value()));
    ASSERT_TRUE(exporter.submitExport(localFile(2)).hasValue());
    ASSERT_TRUE(awaitLocal([&] { return work->prepared == 2 && last.nextClaimBytes != 0; }));
    EXPECT_EQ(2, last.configuredSlots);
    EXPECT_EQ(1, last.localInFlight);
    EXPECT_EQ(1792ULL << 20, last.runningClaimsBytes);
    EXPECT_EQ(last.runningClaimsBytes, last.nextClaimBytes);
    EXPECT_FALSE(last.admitted);
    EXPECT_EQ(1, work->started);
    work->release.release();
    ASSERT_TRUE(awaitLocal([&] { return work->started == 2; }));
    EXPECT_EQ(1, work->peak);
    work->release.release();
    ASSERT_TRUE(awaitLocal([&] { return last.localInFlight == 0; }));
    EXPECT_EQ(0U, last.runningClaimsBytes);
}

TEST(RuntimeLocalExportResourcesTest, ResourcePressureChangesAdmissionWithoutChangingAppliedOrPendingState)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    MutableLocalMemory memory;
    auto work = std::make_shared<LocalWorkObservation>();
    int completed = 0;
    std::optional<operation::ExportLocalAdmissionObservation> last;
    QObject observer;
    RuntimeResourceLaunchOverrides overrides;
    overrides.activeRenders = ResourceLimitChoice{ResourceLimitMode::Manual, 3};
    operation::ExportSchedulingConfiguration config;
    config.enforceLocalResourceReserve = true;
    config.reservedLogicalProcessors = 0;
    config.localAdmissionObserver = [&](const auto& value) { last = value; };
    auto runtime = connectLocal(localResources(directory.filePath("runtime.ini"), overrides),
                                work,
                                directory.filePath("cache"),
                                config,
                                &memory);
    ReleaseLocalWork cleanup(work);
    auto& exporter = runtime->exportOrchestrator();
    QObject::connect(
        &exporter, &operation::ExportOrchestrator::exportCompleted, &observer, [&](const auto&) { ++completed; });
    for (int i = 0; i < 4; ++i)
        ASSERT_TRUE(exporter.submitExport(localFile(i)).hasValue());
    ASSERT_TRUE(awaitLocal([&] { return last && work->started == 1 && work->prepared == 4; }));
    EXPECT_FALSE(last->availableMemoryBytes);
    EXPECT_EQ(last->localInFlight, 1);
    memory.availableGiB = 11;
    ASSERT_TRUE(awaitLocal([&] { return last->availableMemoryBytes == (11ULL << 30); }));
    EXPECT_EQ(last->localInFlight, 1);
    EXPECT_EQ(work->started, 1);
    const auto limited = runtime->resourceSettingsClient()->resourceSettings();
    ASSERT_TRUE(limited.hasValue());
    EXPECT_EQ(limited.value().activeRendersApplication.appliedValue, 3U);
    EXPECT_EQ(limited.value().activeRendersApplication.state, ResourceSettingsApplicationState::Applied);
    memory.availableGiB = 9;
    ASSERT_TRUE(exporter.submitExport(localFile(4)).hasValue());
    ASSERT_TRUE(awaitLocal([&] { return last->availableMemoryBytes == (9ULL << 30) && work->prepared == 5; }));
    EXPECT_EQ(last->localInFlight, 1);
    work->release.release(1);
    ASSERT_TRUE(awaitLocal([&] { return completed == 1 && work->started == 2; }));
    EXPECT_EQ(work->peak, 1);
    memory.availableGiB = 16;
    const int recoveredLimit = std::clamp(QThread::idealThreadCount(), 1, 3);
    ASSERT_TRUE(
        awaitLocal([&] { return last->availableMemoryBytes == (16ULL << 30) && work->active == recoveredLimit; }));
    EXPECT_EQ(last->localInFlight, recoveredLimit);
    work->release.release(4);
    ASSERT_TRUE(awaitLocal([&] { return completed == 5; }));
    EXPECT_EQ(work->peak, recoveredLimit);
    EXPECT_EQ(exporter.configuredLocalSlotLimit(), 3);
    const auto recovered = runtime->resourceSettingsClient()->resourceSettings();
    ASSERT_TRUE(recovered.hasValue());
    EXPECT_EQ(recovered.value().activeRendersApplication.appliedValue, 3U);
    EXPECT_EQ(recovered.value().activeRendersApplication.state, ResourceSettingsApplicationState::Applied);
}

}  // namespace
}  // namespace flexraw::runtime
