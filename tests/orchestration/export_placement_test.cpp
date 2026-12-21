#include <algorithm>
#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <utility>
#include <vector>

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QSemaphore>
#include <QThread>

#include <gtest/gtest.h>

#include "export_orchestrator.h"
#include "process_memory_probe.h"
#include "system_memory_probe.h"
#include "test_application.h"

namespace flexraw::core::orchestration
{
namespace
{

using namespace std::chrono_literals;

// 목적: 비동기 scheduler callback을 처리하면서 deterministic 조건 대기
// 입력: predicate: 완료 조건, timeoutMilliseconds: 최대 대기 시간
// 출력: 제한 시간 안에 조건이 충족되면 true
[[nodiscard]] bool waitForCondition(const std::function<bool()>& predicate, const int timeoutMilliseconds = 5000)
{
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < timeoutMilliseconds)
    {
        if (predicate())
        {
            return true;
        }
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        QThread::msleep(1);
    }
    QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
    return predicate();
}

// 목적: fake pipeline 검증용 batch request 생성
// 입력: workerCount: request-local Local concurrency cap
// 출력: submit validation을 통과하는 batch request
[[nodiscard]] ExportRequest makeBatchRequest(const int workerCount = 0)
{
    ExportBatchRequest request;
    request.inputFolderPath = QStringLiteral("input");
    request.outputFolderPath = QStringLiteral("output");
    request.workerCount = workerCount;
    return request;
}

// 목적: placement policy와 optional valid Remote target 조립
// 입력: policy: 실행 정책, includeTarget: manual target 포함 여부
// 출력: test용 placement option
[[nodiscard]] ExportPlacementOptions makePlacement(const ExportPlacementPolicy policy, const bool includeTarget = true)
{
    ExportPlacementOptions placement;
    placement.policy = policy;
    if (includeTarget)
    {
        placement.remoteTarget = ExportRemoteTarget{
            QStringLiteral("worker.test"), 47331, QStringLiteral("source-storage"), QStringLiteral("output-storage")};
    }
    return placement;
}

// 목적: 짧은 test cooldown과 명시적 slot limit를 가진 scheduler 설정 생성
// 입력: localSlots/remoteSlots: target별 hard ceiling
// 출력: resource reserve가 비활성화된 deterministic 설정
[[nodiscard]] ExportSchedulingConfiguration makeConfiguration(const int localSlots = 2, const int remoteSlots = 2)
{
    ExportSchedulingConfiguration configuration;
    configuration.localSlotLimit = localSlots;
    configuration.remoteSlotLimit = remoteSlots;
    configuration.maximumRemoteDispatchAttempts = 3;
    configuration.enforceLocalResourceReserve = false;
    configuration.serverBusyCooldown = 5ms;
    configuration.resourceBusyCooldown = 5ms;
    configuration.connectionFailedCooldown = 5ms;
    return configuration;
}

struct ExportObservation
{
    std::optional<ExportResult> completed;
    std::optional<ExportIssue> failed;
    std::vector<types::RequestId> cancelled;
};

// 목적: scheduler terminal signal을 test-owned snapshot에 연결
// 입력: orchestrator: 관찰 대상, observation: 결과 저장소
// 출력: object lifetime 동안 유지되는 direct/queued signal 연결
void observe(ExportOrchestrator& orchestrator, ExportObservation& observation)
{
    QObject::connect(&orchestrator, &ExportOrchestrator::exportCompleted, [&](const ExportResult& result) {
        observation.completed = result;
    });
    QObject::connect(&orchestrator, &ExportOrchestrator::exportFailed, [&](const ExportIssue& issue) {
        observation.failed = issue;
    });
    QObject::connect(&orchestrator, &ExportOrchestrator::exportCancelled, [&](const types::RequestId requestId) {
        observation.cancelled.push_back(requestId);
    });
}

enum class LocalBehavior : std::uint8_t
{
    Succeed,
    FailOddItems,
    BlockUntilReleased,
    BlockUntilCancelled,
};

class ScriptedExportPipeline final : public IExportPipeline
{
public:
    // 목적: item 수와 Local execution 동작이 고정된 fake pipeline 생성
    // 입력: itemCount: prepare 결과 수, behavior: item execution blocking 정책
    // 출력: deterministic pipeline 객체
    explicit ScriptedExportPipeline(const int itemCount, const LocalBehavior behavior = LocalBehavior::Succeed)
        : m_itemCount(itemCount), m_behavior(behavior)
    {}

    std::function<std::optional<std::uint64_t>(const types::FileDescriptor&, const types::CancellationToken&)> header;

    // 목적: 실제 I/O 없이 지연·실패와 서로 다른 원본 면적 재현
    // 입력: source — 준비된 원본, token — request 취소 상태
    // 출력: test에 지정한 원본 pixel 수 또는 미확인
    [[nodiscard]] std::optional<std::uint64_t> readSourcePixels(const types::FileDescriptor& source,
                                                                const types::CancellationToken& token) const override
    {
        return header ? header(source, token) : std::nullopt;
    }

    // 목적: filesystem 접근 없이 immutable item corpus 생성
    // 입력: request: 사용하지 않음, cancellationToken: preparation 취소 확인
    // 출력: 지정된 수의 unique source/output item
    [[nodiscard]] ExportPreparationResult prepare(const ExportRequest&,
                                                  const types::CancellationToken& cancellationToken) const override
    {
        if (cancellationToken.isCancellationRequested())
        {
            return ExportPreparationResult::failure(
                {types::ErrorCode::Cancelled, QStringLiteral("Fake preparation cancelled.")});
        }

        PreparedExport prepared;
        prepared.items.reserve(m_itemCount);
        for (int index = 0; index < m_itemCount; ++index)
        {
            const QString sourcePath = QStringLiteral("item-%1.arw").arg(index);
            const types::FileDescriptor source{
                sourcePath, QStringLiteral("arw"), sourcePath, types::SupportedFileKind::Raw};
            prepared.items.push_back(
                {ExportFileRequest{source, QStringLiteral("item-%1.jpg").arg(index), {}, types::DevelopParams{}, {}},
                 {}});
        }
        return ExportPreparationResult::success(std::move(prepared));
    }

    // 목적: Local slot 사용과 시작 순서를 기록하고 configured blocking 적용
    // 입력: item: 실행 item, cancellationToken: cooperative cancellation 상태
    // 출력: 성공 또는 cancellation item 결과
    [[nodiscard]] ExportItemResult executeItem(const PreparedExportItem& item,
                                               const types::CancellationToken& cancellationToken) const override
    {
        const int active = m_active.fetch_add(1, std::memory_order_relaxed) + 1;
        int previousMaximum = m_maxActive.load(std::memory_order_relaxed);
        while (active > previousMaximum &&
               !m_maxActive.compare_exchange_weak(previousMaximum, active, std::memory_order_relaxed))
        {}
        m_callCount.fetch_add(1, std::memory_order_relaxed);
        {
            const std::scoped_lock lock(m_orderMutex);
            m_startOrder.push_back(item.request.source.path);
        }

        if (m_behavior == LocalBehavior::BlockUntilReleased)
        {
            while (!cancellationToken.isCancellationRequested() && !m_release.tryAcquire(1, 2))
            {}
        }
        else if (m_behavior == LocalBehavior::BlockUntilCancelled)
        {
            while (!cancellationToken.isCancellationRequested())
            {
                QThread::msleep(1);
            }
        }

        m_active.fetch_sub(1, std::memory_order_relaxed);
        if (cancellationToken.isCancellationRequested())
        {
            return {item.request.source.path,
                    item.request.outputPath,
                    false,
                    {types::ErrorCode::Cancelled, QStringLiteral("Fake Local execution cancelled.")},
                    ExportItemFailureKind::Execution};
        }
        if (m_behavior == LocalBehavior::FailOddItems && item.request.source.path.endsWith(QStringLiteral("1.arw")))
        {
            return {item.request.source.path,
                    item.request.outputPath,
                    false,
                    {types::ErrorCode::DecodeFailed, QStringLiteral("Fake Local execution failed.")},
                    ExportItemFailureKind::Execution};
        }
        return {item.request.source.path, item.request.outputPath, true, {}, ExportItemFailureKind::None};
    }

    // 목적: item scheduler test에서 사용되지 않는 legacy entry point 명시
    // 입력: request/token/progress: 사용하지 않음
    // 출력: 호출되면 test failure로 식별 가능한 오류
    [[nodiscard]] ExportPipelineResult execute(const ExportRequest&,
                                               const types::CancellationToken&,
                                               const ExportProgressCallback&) const override
    {
        return ExportPipelineResult::failure(
            {types::ErrorCode::Unknown, QStringLiteral("Legacy execute must not be used by placement tests.")});
    }

    // 목적: blocked Local item을 지정 수만큼 진행 허용
    // 입력: count: release할 item 수
    // 출력: semaphore token 추가
    void release(const int count = 1) const
    {
        m_release.release(count);
    }

    // 목적: 현재까지 시작된 Local item 수 조회
    // 입력: 없음
    // 출력: thread-safe call counter
    [[nodiscard]] int callCount() const
    {
        return m_callCount.load(std::memory_order_relaxed);
    }

    // 목적: 관찰된 Local 동시 실행 high-water 조회
    // 입력: 없음
    // 출력: maximum active item 수
    [[nodiscard]] int maximumActive() const
    {
        return m_maxActive.load(std::memory_order_relaxed);
    }

    // 목적: Local item 시작 순서 snapshot 반환
    // 입력: 없음
    // 출력: source path 순서
    [[nodiscard]] std::vector<QString> startOrder() const
    {
        const std::scoped_lock lock(m_orderMutex);
        return m_startOrder;
    }

private:
    int m_itemCount{0};
    LocalBehavior m_behavior{LocalBehavior::Succeed};
    mutable QSemaphore m_release;
    mutable std::atomic_int m_callCount{0};
    mutable std::atomic_int m_active{0};
    mutable std::atomic_int m_maxActive{0};
    mutable std::mutex m_orderMutex;
    mutable std::vector<QString> m_startOrder;
};

enum class RemoteOutcome : std::uint8_t
{
    Success,
    Ineligible,
    ServerBusy,
    ResourceBusy,
    ConnectionFailed,
    ConnectionLost,
    TimedOut,
    ProtocolViolation,
    RenderFailed,
};

struct RemoteStep
{
    RemoteOutcome outcome{RemoteOutcome::Success};
    bool accepted{true};
    bool blockBeforeAccepted{false};
    bool blockAfterAccepted{false};
    std::optional<std::chrono::milliseconds> retryAfter;
};

class ScriptedRemotePort final : public IRemoteExportExecutionPort
{
public:
    // 목적: Remote dispatch별 고정 결과 sequence를 가진 fake port 생성
    // 입력: steps: call 순서별 acceptance/blocking/outcome
    // 출력: deterministic Remote execution adapter
    explicit ScriptedRemotePort(std::vector<RemoteStep> steps) : m_steps(std::move(steps)) {}

    // 목적: handshake와 running lifecycle을 기록해 normalized Remote 결과 반환
    // 입력: target/item/token/accepted: Remote execution port 계약
    // 출력: scripted success 또는 typed failure
    [[nodiscard]] RemoteExportExecutionResult execute(const ExportRemoteTarget&,
                                                      const PreparedExportItem& item,
                                                      const types::CancellationToken& cancellationToken,
                                                      const RemoteExportAcceptedCallback& accepted) const override
    {
        const int callIndex = m_callCount.fetch_add(1, std::memory_order_relaxed);
        const RemoteStep step = callIndex < static_cast<int>(m_steps.size()) ? m_steps[callIndex] : RemoteStep{};
        const int activeHandshake = m_activeHandshakes.fetch_add(1, std::memory_order_relaxed) + 1;
        updateMaximum(m_maxHandshakes, activeHandshake);

        if (step.blockBeforeAccepted)
        {
            m_dispatchingCount.fetch_add(1, std::memory_order_relaxed);
            while (!cancellationToken.isCancellationRequested() && !m_handshakeRelease.tryAcquire(1, 2))
            {}
        }
        if (cancellationToken.isCancellationRequested())
        {
            m_activeHandshakes.fetch_sub(1, std::memory_order_relaxed);
            m_finishedCount.fetch_add(1, std::memory_order_relaxed);
            return cancelledFailure(false);
        }

        if (step.accepted)
        {
            accepted();
            m_acceptedCount.fetch_add(1, std::memory_order_relaxed);
        }
        m_activeHandshakes.fetch_sub(1, std::memory_order_relaxed);

        if (step.accepted)
        {
            const int activeExecution = m_activeExecutions.fetch_add(1, std::memory_order_relaxed) + 1;
            updateMaximum(m_maxExecutions, activeExecution);
            if (step.blockAfterAccepted)
            {
                m_runningCount.fetch_add(1, std::memory_order_relaxed);
                while (!cancellationToken.isCancellationRequested() && !m_executionRelease.tryAcquire(1, 2))
                {}
            }
            m_activeExecutions.fetch_sub(1, std::memory_order_relaxed);
        }

        m_finishedCount.fetch_add(1, std::memory_order_relaxed);
        if (cancellationToken.isCancellationRequested())
        {
            return cancelledFailure(step.accepted);
        }
        if (step.outcome == RemoteOutcome::Success)
        {
            return RemoteExportExecutionResult::success(
                {item.request.source.path, item.request.outputPath, true, {}, ExportItemFailureKind::None});
        }
        return RemoteExportExecutionResult::failure(makeFailure(step));
    }

    // 목적: blocked Remote handshake를 지정 수만큼 진행 허용
    // 입력: count: release할 handshake 수
    // 출력: semaphore token 추가
    void releaseHandshake(const int count = 1) const
    {
        m_handshakeRelease.release(count);
    }

    // 목적: accepted 후 blocked Remote execution을 지정 수만큼 진행 허용
    // 입력: count: release할 running job 수
    // 출력: semaphore token 추가
    void releaseExecution(const int count = 1) const
    {
        m_executionRelease.release(count);
    }

    // 목적: Remote execute 호출 수 조회
    // 입력: 없음
    // 출력: dispatch attempt 수
    [[nodiscard]] int callCount() const
    {
        return m_callCount.load(std::memory_order_relaxed);
    }

    // 목적: Worker acceptance callback 호출 수 조회
    // 입력: 없음
    // 출력: accepted job 수
    [[nodiscard]] int acceptedCount() const
    {
        return m_acceptedCount.load(std::memory_order_relaxed);
    }

    // 목적: dispatch handshake blocking 지점 도달 수 조회
    // 입력: 없음
    // 출력: dispatching 관찰 수
    [[nodiscard]] int dispatchingCount() const
    {
        return m_dispatchingCount.load(std::memory_order_relaxed);
    }

    // 목적: accepted execution blocking 지점 도달 수 조회
    // 입력: 없음
    // 출력: running 관찰 수
    [[nodiscard]] int runningCount() const
    {
        return m_runningCount.load(std::memory_order_relaxed);
    }

    // 목적: 종료된 fake Remote execute 수 조회
    // 입력: 없음
    // 출력: terminal return 수
    [[nodiscard]] int finishedCount() const
    {
        return m_finishedCount.load(std::memory_order_relaxed);
    }

    // 목적: 동시에 진행된 Remote handshake high-water 조회
    // 입력: 없음
    // 출력: maximum active handshake 수
    [[nodiscard]] int maximumHandshakes() const
    {
        return m_maxHandshakes.load(std::memory_order_relaxed);
    }

    // 목적: 동시에 accepted 상태였던 Remote execution high-water 조회
    // 입력: 없음
    // 출력: maximum active Remote execution 수
    [[nodiscard]] int maximumExecutions() const
    {
        return m_maxExecutions.load(std::memory_order_relaxed);
    }

private:
    // 목적: atomic high-water counter를 lock 없이 갱신
    // 입력: maximum: 누적 최대값, candidate: 새 관찰값
    // 출력: candidate가 클 때 maximum 갱신
    static void updateMaximum(std::atomic_int& maximum, const int candidate)
    {
        int previous = maximum.load(std::memory_order_relaxed);
        while (candidate > previous && !maximum.compare_exchange_weak(previous, candidate, std::memory_order_relaxed))
        {}
    }

    // 목적: cancellation을 normalized Remote failure로 생성
    // 입력: workerAccepted: acceptance 이전/이후 구분
    // 출력: Cancelled failure result
    [[nodiscard]] static RemoteExportExecutionResult cancelledFailure(const bool workerAccepted)
    {
        return RemoteExportExecutionResult::failure(
            {RemoteExportFailureCode::Cancelled,
             {types::ErrorCode::Cancelled, QStringLiteral("Fake Remote execution cancelled.")},
             {},
             workerAccepted});
    }

    // 목적: scripted outcome을 scheduler가 소비하는 failure code로 변환
    // 입력: step: acceptance/outcome/retryAfter 값
    // 출력: normalized Remote failure
    [[nodiscard]] static RemoteExportFailure makeFailure(const RemoteStep& step)
    {
        RemoteExportFailureCode code = RemoteExportFailureCode::ConnectionFailed;
        switch (step.outcome)
        {
        case RemoteOutcome::Ineligible:
            code = RemoteExportFailureCode::Ineligible;
            break;
        case RemoteOutcome::ServerBusy:
            code = RemoteExportFailureCode::ServerBusy;
            break;
        case RemoteOutcome::ResourceBusy:
            code = RemoteExportFailureCode::ResourceBusy;
            break;
        case RemoteOutcome::ConnectionFailed:
            code = RemoteExportFailureCode::ConnectionFailed;
            break;
        case RemoteOutcome::ConnectionLost:
            code = RemoteExportFailureCode::ConnectionLost;
            break;
        case RemoteOutcome::TimedOut:
            code = RemoteExportFailureCode::TimedOut;
            break;
        case RemoteOutcome::ProtocolViolation:
            code = RemoteExportFailureCode::ProtocolViolation;
            break;
        case RemoteOutcome::RenderFailed:
            code = RemoteExportFailureCode::RenderFailed;
            break;
        case RemoteOutcome::Success:
            break;
        }
        return {code,
                {types::ErrorCode::Unknown, QStringLiteral("Scripted Remote failure.")},
                step.retryAfter,
                step.accepted};
    }

    std::vector<RemoteStep> m_steps;
    mutable QSemaphore m_handshakeRelease;
    mutable QSemaphore m_executionRelease;
    mutable std::atomic_int m_callCount{0};
    mutable std::atomic_int m_acceptedCount{0};
    mutable std::atomic_int m_dispatchingCount{0};
    mutable std::atomic_int m_runningCount{0};
    mutable std::atomic_int m_finishedCount{0};
    mutable std::atomic_int m_activeHandshakes{0};
    mutable std::atomic_int m_maxHandshakes{0};
    mutable std::atomic_int m_activeExecutions{0};
    mutable std::atomic_int m_maxExecutions{0};
};

class MutableSystemMemoryProbe final : public platform::ISystemMemoryProbe
{
public:
    // 목적: test가 변경할 수 있는 available memory snapshot 생성
    // 입력: availableBytes: 초기 available physical memory 또는 probe 실패 시 nullopt
    // 출력: deterministic memory probe
    explicit MutableSystemMemoryProbe(const std::optional<std::uint64_t> availableBytes)
        : m_availableBytes(availableBytes)
    {}

    // 목적: 현재 configured memory snapshot 반환
    // 입력: 없음
    // 출력: 64 GiB total과 available 값 또는 nullopt
    [[nodiscard]] std::optional<platform::SystemMemorySnapshot> snapshot() const override
    {
        if (!m_availableBytes.has_value())
        {
            return std::nullopt;
        }
        return platform::SystemMemorySnapshot{64ULL * 1024 * 1024 * 1024, *m_availableBytes};
    }

    // 목적: 다음 scheduler resource 재평가에 사용할 available memory 변경
    // 입력: availableBytes: 새 byte 값
    // 출력: scheduler thread에서 snapshot 갱신
    void setAvailableBytes(const std::uint64_t availableBytes)
    {
        m_availableBytes = availableBytes;
    }

private:
    std::optional<std::uint64_t> m_availableBytes;
};

TEST(ExportPlacementTest, LocalOnlyNeverCallsRemote)
{
    (void)test::application();
    auto pipeline = std::make_unique<ScriptedExportPipeline>(3);
    ScriptedExportPipeline* const local = pipeline.get();
    auto remotePort = std::make_unique<ScriptedRemotePort>(std::vector<RemoteStep>(3));
    ScriptedRemotePort* const remote = remotePort.get();
    ExportOrchestrator orchestrator(std::move(pipeline), std::move(remotePort), nullptr, makeConfiguration());
    ExportObservation observation;
    observe(orchestrator, observation);

    ASSERT_TRUE(
        orchestrator.submitExport(makeBatchRequest(), makePlacement(ExportPlacementPolicy::LocalOnly)).hasValue());
    ASSERT_TRUE(waitForCondition([&]() { return observation.completed.has_value(); }));

    EXPECT_EQ(3, local->callCount());
    EXPECT_EQ(0, remote->callCount());
    EXPECT_EQ(3, observation.completed->report.succeededCount);
    EXPECT_EQ(3U, observation.completed->report.scheduling.localExecuted);
}

TEST(ExportPlacementTest, RemoteOnlyNeverFallsBackToLocal)
{
    (void)test::application();
    auto pipeline = std::make_unique<ScriptedExportPipeline>(2);
    ScriptedExportPipeline* const local = pipeline.get();
    auto remotePort = std::make_unique<ScriptedRemotePort>(std::vector<RemoteStep>(2));
    ScriptedRemotePort* const remote = remotePort.get();
    auto configuration = makeConfiguration();
    configuration.enforceLocalResourceReserve = true;
    pipeline->header = [](const auto&, const auto&) {
        ADD_FAILURE() << "RemoteOnly must not read Local headers";
        return std::nullopt;
    };
    ExportOrchestrator orchestrator(std::move(pipeline), std::move(remotePort), nullptr, configuration);
    ExportObservation observation;
    observe(orchestrator, observation);

    ASSERT_TRUE(
        orchestrator.submitExport(makeBatchRequest(), makePlacement(ExportPlacementPolicy::RemoteOnly)).hasValue());
    ASSERT_TRUE(waitForCondition([&]() { return observation.completed.has_value(); }));

    EXPECT_EQ(0, local->callCount());
    EXPECT_EQ(2, remote->callCount());
    EXPECT_EQ(2, observation.completed->report.succeededCount);
    EXPECT_EQ(2U, observation.completed->report.scheduling.remoteExecuted);
}

TEST(ExportPlacementTest, RemoteOnlyProjectsPreExecutionFailureAsDispatchExhausted)
{
    (void)test::application();
    auto pipeline = std::make_unique<ScriptedExportPipeline>(1);
    ScriptedExportPipeline* const local = pipeline.get();
    auto remotePort = std::make_unique<ScriptedRemotePort>(
        std::vector<RemoteStep>{{RemoteOutcome::ServerBusy, false, false, false, {}}});
    ScriptedRemotePort* const remote = remotePort.get();
    ExportOrchestrator orchestrator(std::move(pipeline), std::move(remotePort), nullptr, makeConfiguration(1, 1));
    ExportObservation observation;
    observe(orchestrator, observation);

    ASSERT_TRUE(
        orchestrator.submitExport(makeBatchRequest(), makePlacement(ExportPlacementPolicy::RemoteOnly)).hasValue());
    ASSERT_TRUE(waitForCondition([&]() { return observation.completed.has_value(); }));

    EXPECT_FALSE(observation.failed.has_value());
    EXPECT_EQ(0, local->callCount());
    EXPECT_EQ(1, remote->callCount());
    ASSERT_EQ(1, observation.completed->report.failedCount);
    ASSERT_EQ(1, observation.completed->report.items.size());
    EXPECT_EQ(ExportItemFailureKind::DispatchExhausted, observation.completed->report.items.constFirst().failureKind);
}

TEST(ExportPlacementTest, MixedItemResultsRemainOneCompletedAggregate)
{
    (void)test::application();
    auto pipeline = std::make_unique<ScriptedExportPipeline>(2, LocalBehavior::FailOddItems);
    ExportOrchestrator orchestrator(std::move(pipeline), {}, nullptr, makeConfiguration(2, 1));
    ExportObservation observation;
    observe(orchestrator, observation);

    ASSERT_TRUE(
        orchestrator.submitExport(makeBatchRequest(), makePlacement(ExportPlacementPolicy::LocalOnly)).hasValue());
    ASSERT_TRUE(waitForCondition([&]() { return observation.completed.has_value(); }));

    EXPECT_FALSE(observation.failed.has_value());
    EXPECT_TRUE(observation.cancelled.empty());
    EXPECT_EQ(2, observation.completed->report.totalCount);
    EXPECT_EQ(1, observation.completed->report.succeededCount);
    EXPECT_EQ(1, observation.completed->report.failedCount);
    ASSERT_EQ(2, observation.completed->report.items.size());
    EXPECT_TRUE(observation.completed->report.items[0].succeeded);
    EXPECT_FALSE(observation.completed->report.items[1].succeeded);
    EXPECT_EQ(ExportItemFailureKind::Execution, observation.completed->report.items[1].failureKind);
}

TEST(ExportPlacementTest, AutoWithoutUsableRemoteProfileContinuesLocally)
{
    (void)test::application();
    auto pipeline = std::make_unique<ScriptedExportPipeline>(1);
    ScriptedExportPipeline* const local = pipeline.get();
    auto remotePort = std::make_unique<ScriptedRemotePort>(std::vector<RemoteStep>(1));
    ScriptedRemotePort* const remote = remotePort.get();
    ExportOrchestrator orchestrator(std::move(pipeline), std::move(remotePort), nullptr, makeConfiguration());
    ExportObservation observation;
    observe(orchestrator, observation);
    ExportPlacementOptions placement = makePlacement(ExportPlacementPolicy::Auto);
    placement.remoteTarget->host.clear();

    ASSERT_TRUE(orchestrator.submitExport(makeBatchRequest(), std::move(placement)).hasValue());
    ASSERT_TRUE(waitForCondition([&]() { return observation.completed.has_value(); }));

    EXPECT_EQ(1, local->callCount());
    EXPECT_EQ(0, remote->callCount());
    EXPECT_EQ(1, observation.completed->report.succeededCount);
}

TEST(ExportPlacementTest, AutoUsesLocalAndRemoteAtTheSameTime)
{
    (void)test::application();
    auto pipeline = std::make_unique<ScriptedExportPipeline>(2, LocalBehavior::BlockUntilReleased);
    ScriptedExportPipeline* const local = pipeline.get();
    auto remotePort =
        std::make_unique<ScriptedRemotePort>(std::vector<RemoteStep>{{RemoteOutcome::Success, true, false, true, {}}});
    ScriptedRemotePort* const remote = remotePort.get();
    ExportOrchestrator orchestrator(std::move(pipeline), std::move(remotePort), nullptr, makeConfiguration(1, 1));
    ExportObservation observation;
    observe(orchestrator, observation);

    ASSERT_TRUE(orchestrator.submitExport(makeBatchRequest(), makePlacement(ExportPlacementPolicy::Auto)).hasValue());
    ASSERT_TRUE(waitForCondition([&]() { return local->callCount() == 1 && remote->runningCount() == 1; }));
    EXPECT_EQ(1, local->maximumActive());
    EXPECT_EQ(1, remote->maximumExecutions());

    local->release();
    remote->releaseExecution();
    ASSERT_TRUE(waitForCondition([&]() { return observation.completed.has_value(); }));
    EXPECT_EQ(2, observation.completed->report.succeededCount);
    EXPECT_EQ(1U, observation.completed->report.scheduling.localExecuted);
    EXPECT_EQ(1U, observation.completed->report.scheduling.remoteExecuted);
}

TEST(ExportPlacementTest, RemoteDispatchHandshakeIsSerializedWhileAcceptedJobsOverlap)
{
    (void)test::application();
    auto pipeline = std::make_unique<ScriptedExportPipeline>(2);
    auto remotePort = std::make_unique<ScriptedRemotePort>(std::vector<RemoteStep>{
        {RemoteOutcome::Success, true, true, true, {}}, {RemoteOutcome::Success, true, true, true, {}}});
    ScriptedRemotePort* const remote = remotePort.get();
    ExportOrchestrator orchestrator(std::move(pipeline), std::move(remotePort), nullptr, makeConfiguration(1, 2));
    ExportObservation observation;
    observe(orchestrator, observation);

    ASSERT_TRUE(
        orchestrator.submitExport(makeBatchRequest(), makePlacement(ExportPlacementPolicy::RemoteOnly)).hasValue());
    ASSERT_TRUE(waitForCondition([&]() { return remote->dispatchingCount() == 1; }));
    QThread::msleep(20);
    QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
    EXPECT_EQ(1, remote->callCount());

    remote->releaseHandshake();
    ASSERT_TRUE(waitForCondition([&]() { return remote->dispatchingCount() == 2; }));
    EXPECT_EQ(1, remote->maximumHandshakes());
    remote->releaseHandshake();
    ASSERT_TRUE(waitForCondition([&]() { return remote->runningCount() == 2; }));
    EXPECT_EQ(2, remote->maximumExecutions());

    remote->releaseExecution(2);
    ASSERT_TRUE(waitForCondition([&]() { return observation.completed.has_value(); }));
    EXPECT_EQ(2, observation.completed->report.succeededCount);
}

TEST(ExportPlacementTest, AutoFallsBackLocallyOnlyForNotStartedRemoteFailures)
{
    (void)test::application();
    const std::vector<RemoteStep> steps{{RemoteOutcome::Ineligible, false, false, false, {}},
                                        {RemoteOutcome::ServerBusy, false, false, false, {}},
                                        {RemoteOutcome::ResourceBusy, true, false, false, 1ms},
                                        {RemoteOutcome::ConnectionFailed, false, false, false, {}}};

    for (const RemoteStep& step : steps)
    {
        SCOPED_TRACE(static_cast<int>(step.outcome));
        auto pipeline = std::make_unique<ScriptedExportPipeline>(1);
        ScriptedExportPipeline* const local = pipeline.get();
        auto remotePort = std::make_unique<ScriptedRemotePort>(std::vector<RemoteStep>{step});
        ScriptedRemotePort* const remote = remotePort.get();
        ExportOrchestrator orchestrator(std::move(pipeline), std::move(remotePort), nullptr, makeConfiguration(1, 1));
        ExportObservation observation;
        observe(orchestrator, observation);

        ASSERT_TRUE(
            orchestrator.submitExport(makeBatchRequest(), makePlacement(ExportPlacementPolicy::Auto)).hasValue());
        ASSERT_TRUE(waitForCondition([&]() { return observation.completed.has_value(); }));
        EXPECT_EQ(1, remote->callCount());
        EXPECT_EQ(1, local->callCount());
        EXPECT_EQ(1, observation.completed->report.succeededCount);
    }
}

TEST(ExportPlacementTest, AutoDoesNotRepeatUnknownOutcomeLocally)
{
    (void)test::application();
    auto pipeline = std::make_unique<ScriptedExportPipeline>(1);
    ScriptedExportPipeline* const local = pipeline.get();
    auto remotePort = std::make_unique<ScriptedRemotePort>(
        std::vector<RemoteStep>{{RemoteOutcome::TimedOut, true, false, false, {}}});
    ExportOrchestrator orchestrator(std::move(pipeline), std::move(remotePort), nullptr, makeConfiguration(1, 1));
    ExportObservation observation;
    observe(orchestrator, observation);

    ASSERT_TRUE(orchestrator.submitExport(makeBatchRequest(), makePlacement(ExportPlacementPolicy::Auto)).hasValue());
    ASSERT_TRUE(waitForCondition([&]() { return observation.completed.has_value(); }));

    EXPECT_EQ(0, local->callCount());
    ASSERT_EQ(1, observation.completed->report.failedCount);
    ASSERT_EQ(1, observation.completed->report.items.size());
    EXPECT_EQ(ExportItemFailureKind::Ambiguous, observation.completed->report.items.constFirst().failureKind);
    EXPECT_EQ(1U, observation.completed->report.scheduling.ambiguous);
}

TEST(ExportPlacementTest, CancelsRemoteDispatchingAndRunningWithoutRequeue)
{
    (void)test::application();
    for (const bool cancelAfterAcceptance : {false, true})
    {
        SCOPED_TRACE(cancelAfterAcceptance);
        auto pipeline = std::make_unique<ScriptedExportPipeline>(1);
        ScriptedExportPipeline* const local = pipeline.get();
        const RemoteStep step{
            RemoteOutcome::Success, cancelAfterAcceptance, !cancelAfterAcceptance, cancelAfterAcceptance, {}};
        auto remotePort = std::make_unique<ScriptedRemotePort>(std::vector<RemoteStep>{step});
        ScriptedRemotePort* const remote = remotePort.get();
        ExportOrchestrator orchestrator(std::move(pipeline), std::move(remotePort), nullptr, makeConfiguration(1, 1));
        ExportObservation observation;
        observe(orchestrator, observation);

        const ExportSubmissionResult submitted =
            orchestrator.submitExport(makeBatchRequest(), makePlacement(ExportPlacementPolicy::Auto));
        ASSERT_TRUE(submitted.hasValue());
        ASSERT_TRUE(waitForCondition(
            [&]() { return cancelAfterAcceptance ? remote->runningCount() == 1 : remote->dispatchingCount() == 1; }));
        EXPECT_TRUE(orchestrator.cancelExport(submitted.value()));
        ASSERT_TRUE(waitForCondition([&]() { return remote->finishedCount() == 1; }));
        EXPECT_EQ(1U, observation.cancelled.size());
        EXPECT_FALSE(observation.completed.has_value());
        EXPECT_EQ(0, local->callCount());
    }
}

TEST(ExportPlacementTest, AggregateCancellationDrainsRunningItemAndDropsQueuedItems)
{
    (void)test::application();
    auto pipeline = std::make_unique<ScriptedExportPipeline>(3, LocalBehavior::BlockUntilReleased);
    ScriptedExportPipeline* const local = pipeline.get();
    ExportOrchestrator orchestrator(std::move(pipeline), {}, nullptr, makeConfiguration(1, 1));
    std::vector<ExportProgress> progressEvents;
    std::vector<ExportResult> completedEvents;
    std::vector<ExportIssue> failedEvents;
    std::vector<types::RequestId> cancelledEvents;
    QObject::connect(&orchestrator, &ExportOrchestrator::exportProgressed, [&](const ExportProgress& progress) {
        progressEvents.push_back(progress);
    });
    QObject::connect(&orchestrator, &ExportOrchestrator::exportCompleted, [&](const ExportResult& result) {
        completedEvents.push_back(result);
    });
    QObject::connect(&orchestrator, &ExportOrchestrator::exportFailed, [&](const ExportIssue& issue) {
        failedEvents.push_back(issue);
    });
    QObject::connect(&orchestrator, &ExportOrchestrator::exportCancelled, [&](const types::RequestId requestId) {
        cancelledEvents.push_back(requestId);
    });

    const ExportSubmissionResult cancelled =
        orchestrator.submitExport(makeBatchRequest(), makePlacement(ExportPlacementPolicy::LocalOnly));
    ASSERT_TRUE(cancelled.hasValue());
    ASSERT_TRUE(waitForCondition([&]() { return local->callCount() == 1; }));
    ASSERT_TRUE(orchestrator.cancelExport(cancelled.value()));

    const ExportSubmissionResult independent =
        orchestrator.submitExport(makeBatchRequest(), makePlacement(ExportPlacementPolicy::LocalOnly));
    ASSERT_TRUE(independent.hasValue());
    ASSERT_TRUE(waitForCondition([&]() { return local->callCount() == 2; }));
    local->release(3);
    ASSERT_TRUE(waitForCondition([&]() {
        return std::ranges::any_of(completedEvents,
                                   [&](const ExportResult& result) { return result.requestId == independent.value(); });
    }));
    QCoreApplication::processEvents(QEventLoop::AllEvents, 20);

    EXPECT_EQ(4, local->callCount());
    EXPECT_EQ(1, std::ranges::count(cancelledEvents, cancelled.value()));
    EXPECT_EQ(0, std::ranges::count_if(progressEvents, [&](const ExportProgress& progress) {
                  return progress.requestId == cancelled.value();
              }));
    EXPECT_EQ(0, std::ranges::count_if(completedEvents, [&](const ExportResult& result) {
                  return result.requestId == cancelled.value();
              }));
    EXPECT_EQ(0, std::ranges::count_if(failedEvents, [&](const ExportIssue& issue) {
                  return issue.requestId == cancelled.value();
              }));
}

TEST(ExportPlacementTest, LocalQueueKeepsStableOrderAndSlotLimit)
{
    (void)test::application();
    auto pipeline = std::make_unique<ScriptedExportPipeline>(3, LocalBehavior::BlockUntilReleased);
    ScriptedExportPipeline* const local = pipeline.get();
    ExportOrchestrator orchestrator(std::move(pipeline), 1);
    ExportObservation observation;
    observe(orchestrator, observation);

    ASSERT_TRUE(
        orchestrator.submitExport(makeBatchRequest(), makePlacement(ExportPlacementPolicy::LocalOnly)).hasValue());
    for (int expected = 1; expected <= 3; ++expected)
    {
        ASSERT_TRUE(waitForCondition([&]() { return local->callCount() == expected; }));
        local->release();
    }
    ASSERT_TRUE(waitForCondition([&]() { return observation.completed.has_value(); }));

    EXPECT_EQ(1, local->maximumActive());
    EXPECT_EQ((std::vector<QString>{
                  QStringLiteral("item-0.arw"), QStringLiteral("item-1.arw"), QStringLiteral("item-2.arw")}),
              local->startOrder());
}

constexpr std::uint64_t GiB = 1024ULL * 1024 * 1024;

class LocalResidentProbe final : public platform::IProcessMemoryProbe
{
public:
    std::optional<std::uint64_t> resident;

    // 목적: owner thread에서 제어하는 resident 변화와 probe 실패 재현
    // 입력: 없음
    // 출력: 현재 resident와 구분 가능한 peak 또는 미확인
    [[nodiscard]] std::optional<platform::ProcessMemorySnapshot> snapshot() const override
    {
        if (!resident)
        {
            return std::nullopt;
        }
        return platform::ProcessMemorySnapshot{*resident, 32 * GiB};
    }
};

// 목적: 실제 Local admission을 켜고 마지막 판정과 물리 실행 수 관측
// 입력: last — observer 저장소, limit — 전체 Local 상한
// 출력: CPU 예약이 없는 test 설정
[[nodiscard]] ExportSchedulingConfiguration memoryConfiguration(ExportLocalAdmissionObservation& last, int limit)
{
    auto configuration = makeConfiguration(limit, 1);
    configuration.enforceLocalResourceReserve = true;
    configuration.reservedLogicalProcessors = 0;
    configuration.localAdmissionObserver = [&](const auto& sample) { last = sample; };
    return configuration;
}

TEST(ExportPlacementTest, OversizeHeadWaitsThenRunsAloneBeforeSmallerItem)
{
    (void)test::application();
    MutableSystemMemoryProbe system(11 * GiB);
    ExportLocalAdmissionObservation last;
    auto pipeline = std::make_unique<ScriptedExportPipeline>(3, LocalBehavior::BlockUntilReleased);
    auto* local = pipeline.get();
    std::atomic_int reads{0};
    pipeline->header = [&](const auto& source, const auto&) {
        ++reads;
        return source.path == QStringLiteral("item-1.arw") ? 100'000'000U : 24'000'000U;
    };
    ExportObservation observation;
    ExportOrchestrator orchestrator(std::move(pipeline), {}, &system, nullptr, memoryConfiguration(last, 2));
    observe(orchestrator, observation);

    ASSERT_TRUE(orchestrator.submitExport(makeBatchRequest()).hasValue());
    ASSERT_TRUE(waitForCondition([&] {
        return reads == 3 && local->callCount() == 1 && last.nextClaimBytes == 1'700'000'000 && !last.admitted;
    }));
    EXPECT_EQ(408'000'000U, last.runningClaimsBytes);
    EXPECT_EQ(1U, orchestrator.schedulingMetrics().localDispatchAttempts);
    local->release();
    ASSERT_TRUE(waitForCondition([&] {
        return local->callCount() == 2 && last.runningClaimsBytes == 1'700'000'000 &&
               last.nextClaimBytes == 408'000'000;
    }));
    EXPECT_FALSE(last.admitted);
    local->release(2);
    ASSERT_TRUE(waitForCondition([&] { return observation.completed.has_value(); }));
    EXPECT_EQ(1, local->maximumActive());
    EXPECT_EQ((std::vector<QString>{
                  QStringLiteral("item-0.arw"), QStringLiteral("item-1.arw"), QStringLiteral("item-2.arw")}),
              local->startOrder());
}

TEST(ExportPlacementTest, MixedSourceSizesShareExactlyTheAvailableBudget)
{
    (void)test::application();
    constexpr std::uint64_t Combined = 408'000'000 + 714'000'000;
    MutableSystemMemoryProbe system(10 * GiB + Combined);
    ExportLocalAdmissionObservation last;
    auto pipeline = std::make_unique<ScriptedExportPipeline>(3, LocalBehavior::BlockUntilReleased);
    auto* local = pipeline.get();
    pipeline->header = [](const auto& source, const auto&) {
        if (source.path == QStringLiteral("item-0.arw"))
        {
            return 24'000'000U;
        }
        return source.path == QStringLiteral("item-1.arw") ? 42'000'000U : 61'000'000U;
    };
    ExportObservation observation;
    ExportOrchestrator orchestrator(std::move(pipeline), {}, &system, nullptr, memoryConfiguration(last, 3));
    observe(orchestrator, observation);
    ASSERT_TRUE(orchestrator.submitExport(makeBatchRequest()).hasValue());
    const int expected = std::clamp(QThread::idealThreadCount(), 1, 2);
    ASSERT_TRUE(waitForCondition(
        [&] { return local->callCount() == expected && last.localInFlight == expected && last.nextClaimBytes != 0; }));
    EXPECT_FALSE(last.admitted);
    EXPECT_EQ(expected == 2 ? Combined : 408'000'000U, last.runningClaimsBytes);
    EXPECT_EQ(expected == 2 ? 1'037'000'000U : 714'000'000U, last.nextClaimBytes);
    local->release(3);
    ASSERT_TRUE(waitForCondition([&] { return observation.completed.has_value(); }));
    EXPECT_EQ(3, observation.completed->report.succeededCount);
}

TEST(ExportPlacementTest, HeaderWindowStopsBehindBlockedHeadAndReadsInEnqueueOrder)
{
    (void)test::application();
    MutableSystemMemoryProbe system(10 * GiB);
    ExportLocalAdmissionObservation last;
    auto pipeline = std::make_unique<ScriptedExportPipeline>(1000, LocalBehavior::BlockUntilReleased);
    const auto* owner = QThread::currentThread();
    std::atomic_int reads{0};
    pipeline->header = [&](const auto& source, const auto&) {
        EXPECT_NE(owner, QThread::currentThread());
        EXPECT_EQ(QStringLiteral("item-%1.arw").arg(reads.fetch_add(1)), source.path);
        return 42'000'000U;
    };
    ExportOrchestrator orchestrator(std::move(pipeline), {}, &system, nullptr, memoryConfiguration(last, 2));
    const auto request = orchestrator.submitExport(makeBatchRequest());
    ASSERT_TRUE(request.hasValue());
    ASSERT_TRUE(waitForCondition(
        [&] { return reads >= 3 && last.localInFlight == 1 && last.nextClaimBytes != 0 && !last.admitted; }));
    EXPECT_EQ(3, reads.load());
    EXPECT_EQ(1U, orchestrator.schedulingMetrics().localDispatchAttempts);
    EXPECT_TRUE(orchestrator.cancelExport(request.value()));
}

TEST(ExportPlacementTest, ShutdownCancelsAndDrainsHeaderBeforePipelineDestruction)
{
    (void)test::application();
    MutableSystemMemoryProbe system(16 * GiB);
    ExportLocalAdmissionObservation last;
    std::atomic_bool entered{false}, returned{false};
    auto pipeline = std::make_unique<ScriptedExportPipeline>(3);
    pipeline->header = [&](const auto&, const auto& token) {
        entered = true;
        const auto deadline = std::chrono::steady_clock::now() + 5s;
        while (!token.isCancellationRequested() && std::chrono::steady_clock::now() < deadline)
        {
            QThread::msleep(1);
        }
        returned = token.isCancellationRequested();
        return std::nullopt;
    };
    {
        ExportOrchestrator orchestrator(std::move(pipeline), {}, &system, nullptr, memoryConfiguration(last, 2));
        ASSERT_TRUE(orchestrator.submitExport(makeBatchRequest()).hasValue());
        ASSERT_TRUE(waitForCondition([&] { return entered.load(); }));
        EXPECT_EQ(0U, orchestrator.schedulingMetrics().localDispatchAttempts);
    }
    EXPECT_TRUE(returned.load());
}

TEST(ExportPlacementTest, HeaderExceptionUsesUnknownClaimAndStillExecutes)
{
    (void)test::application();
    MutableSystemMemoryProbe system(16 * GiB);
    ExportLocalAdmissionObservation last;
    auto pipeline = std::make_unique<ScriptedExportPipeline>(1, LocalBehavior::BlockUntilReleased);
    auto* local = pipeline.get();
    pipeline->header = [](const auto&, const auto&) -> std::optional<std::uint64_t> {
        throw std::runtime_error("header unavailable");
    };
    ExportObservation observation;
    ExportOrchestrator orchestrator(std::move(pipeline), {}, &system, nullptr, memoryConfiguration(last, 2));
    observe(orchestrator, observation);
    ASSERT_TRUE(orchestrator.submitExport(makeBatchRequest()).hasValue());
    ASSERT_TRUE(waitForCondition([&] { return local->callCount() == 1; }));
    EXPECT_EQ(7 * GiB / 4, last.runningClaimsBytes);
    local->release();
    ASSERT_TRUE(waitForCondition([&] { return observation.completed.has_value(); }));
    EXPECT_EQ(1, observation.completed->report.succeededCount);
}

TEST(ExportPlacementTest, ResidentGrowthRecoversOnlyAfterAValidBaselineAndResetsAtIdle)
{
    (void)test::application();
    MutableSystemMemoryProbe system(12 * GiB);
    LocalResidentProbe process;
    process.resident = GiB;
    ExportLocalAdmissionObservation last;
    auto pipeline = std::make_unique<ScriptedExportPipeline>(2, LocalBehavior::BlockUntilReleased);
    auto* local = pipeline.get();
    ExportObservation observation;
    ExportOrchestrator orchestrator(std::move(pipeline), {}, &system, &process, memoryConfiguration(last, 2));
    observe(orchestrator, observation);
    ASSERT_TRUE(orchestrator.submitExport(makeBatchRequest()).hasValue());
    ASSERT_TRUE(
        waitForCondition([&] { return last.localInFlight == 1 && last.nextClaimBytes && local->callCount() == 1; }));
    EXPECT_FALSE(last.admitted);
    EXPECT_EQ(0U, last.recoveredBytes);
    EXPECT_EQ(GiB, last.baselineResidentBytes);
    process.resident = 3 * GiB;
    const int expected = std::clamp(QThread::idealThreadCount(), 1, 2);
    ASSERT_TRUE(waitForCondition(
        [&] { return local->callCount() == expected && (expected == 2 || last.recoveredBytes == 7 * GiB / 4); }));
    local->release(2);
    ASSERT_TRUE(waitForCondition([&] { return observation.completed.has_value(); }));

    observation.completed.reset();
    ASSERT_TRUE(orchestrator.submitExport(makeBatchRequest()).hasValue());
    ASSERT_TRUE(
        waitForCondition([&] { return last.localInFlight == 1 && last.nextClaimBytes && local->callCount() == 3; }));
    EXPECT_EQ(0U, last.recoveredBytes);
    EXPECT_FALSE(last.admitted);
    EXPECT_EQ(3 * GiB, last.baselineResidentBytes);
    process.resident.reset();
    system.setAvailableBytes(13 * GiB);
    ASSERT_TRUE(waitForCondition([&] { return last.availableMemoryBytes == 13 * GiB; }));
    EXPECT_FALSE(last.residentBytes);
    EXPECT_EQ(0U, last.recoveredBytes);
    EXPECT_FALSE(last.admitted);
    local->release(2);
    ASSERT_TRUE(waitForCondition([&] { return observation.completed.has_value(); }));
}

// 목적: resource 제약이 있어도 Local batch 전체가 한 번에 하나씩 진행되는지 검증
// 입력: memoryProbe: 가용 메모리 조회 대상, reservedLogicalProcessors: 예약할 logical CPU 수
// 출력: 마지막 admission 관측값을 last에 기록
void expectSerialLocalBatch(const platform::ISystemMemoryProbe* memoryProbe,
                            const int reservedLogicalProcessors,
                            ExportLocalAdmissionObservation& last)
{
    (void)test::application();
    ExportSchedulingConfiguration configuration = makeConfiguration(4, 1);
    configuration.enforceLocalResourceReserve = true;
    configuration.reservedLogicalProcessors = reservedLogicalProcessors;
    configuration.localAdmissionObserver = [&](const ExportLocalAdmissionObservation& decision) {
        if (decision.nextClaimBytes != 0)
        {
            last = decision;
            EXPECT_EQ(decision.localInFlight == 0, decision.admitted);
        }
        EXPECT_LE(decision.localInFlight, 1);
    };
    auto pipeline = std::make_unique<ScriptedExportPipeline>(3, LocalBehavior::BlockUntilReleased);
    ScriptedExportPipeline* const local = pipeline.get();
    ExportObservation observation;
    ExportOrchestrator orchestrator(std::move(pipeline), {}, memoryProbe, configuration);
    observe(orchestrator, observation);

    ASSERT_TRUE(
        orchestrator.submitExport(makeBatchRequest(), makePlacement(ExportPlacementPolicy::LocalOnly)).hasValue());
    for (int expected = 1; expected <= 3; ++expected)
    {
        ASSERT_TRUE(waitForCondition([&]() { return local->callCount() == expected; }));
        EXPECT_EQ(expected, orchestrator.schedulingMetrics().localDispatchAttempts);
        local->release();
    }
    ASSERT_TRUE(waitForCondition([&]() { return observation.completed.has_value(); }));
    EXPECT_EQ(3, observation.completed->report.succeededCount);
    EXPECT_EQ(1, local->maximumActive());
}

TEST(ExportPlacementTest, LocalBatchProgressesSeriallyAtOrBelowMemoryReserve)
{
    for (const auto available : {10 * GiB, 9 * GiB})
    {
        SCOPED_TRACE(available);
        MutableSystemMemoryProbe memoryProbe(available);
        ExportLocalAdmissionObservation last;
        expectSerialLocalBatch(&memoryProbe, 0, last);
        EXPECT_EQ(available, last.availableMemoryBytes);
        EXPECT_EQ(10 * GiB, last.reserveBytes);
        EXPECT_EQ(0U, last.recoveredBytes);
    }
}

TEST(ExportPlacementTest, LocalBatchProgressesSeriallyWhenMemorySlotsRoundDownToZero)
{
    MutableSystemMemoryProbe memoryProbe(11 * GiB - 1);
    ExportLocalAdmissionObservation last;
    expectSerialLocalBatch(&memoryProbe, 0, last);
    EXPECT_EQ(11 * GiB - 1, last.availableMemoryBytes);
    EXPECT_EQ(7 * GiB / 4, last.nextClaimBytes);
}

TEST(ExportPlacementTest, LocalBatchProgressesSeriallyWhenMemoryProbeFails)
{
    MutableSystemMemoryProbe memoryProbe(std::nullopt);
    ExportLocalAdmissionObservation last;
    expectSerialLocalBatch(&memoryProbe, 0, last);
    EXPECT_FALSE(last.availableMemoryBytes);
    EXPECT_EQ(0U, last.reserveBytes);
    EXPECT_EQ(0U, last.recoveredBytes);
}

TEST(ExportPlacementTest, LocalBatchProgressesSeriallyWithoutMemoryProbe)
{
    ExportLocalAdmissionObservation last;
    expectSerialLocalBatch(nullptr, 0, last);
    EXPECT_FALSE(last.availableMemoryBytes);
    EXPECT_EQ(0U, last.reserveBytes);
    EXPECT_EQ(0U, last.recoveredBytes);
}

TEST(ExportPlacementTest, LocalBatchProgressesSeriallyWhenProcessorReserveExceedsThreadCount)
{
    MutableSystemMemoryProbe memoryProbe(14 * GiB);
    ExportLocalAdmissionObservation last;
    expectSerialLocalBatch(&memoryProbe, QThread::idealThreadCount() + 1, last);
    EXPECT_EQ(14 * GiB, last.availableMemoryBytes);
    EXPECT_EQ(0, last.cpuSlots);
    EXPECT_EQ(10 * GiB, last.reserveBytes);
}

TEST(ExportPlacementTest, LocalBatchUsesAdditionalSlotsWhenMemoryRecovers)
{
    (void)test::application();
    MutableSystemMemoryProbe memoryProbe(10 * GiB);
    ExportSchedulingConfiguration configuration = makeConfiguration(4, 1);
    configuration.enforceLocalResourceReserve = true;
    configuration.reservedLogicalProcessors = 0;
    ExportLocalAdmissionObservation last;
    configuration.localAdmissionObserver = [&](const auto& decision) { last = decision; };
    auto pipeline = std::make_unique<ScriptedExportPipeline>(3, LocalBehavior::BlockUntilReleased);
    pipeline->header = [](const auto&, const auto&) { return 61'000'000U; };
    ScriptedExportPipeline* const local = pipeline.get();
    ExportObservation observation;
    ExportOrchestrator orchestrator(std::move(pipeline), {}, &memoryProbe, configuration);
    observe(orchestrator, observation);

    ASSERT_TRUE(
        orchestrator.submitExport(makeBatchRequest(), makePlacement(ExportPlacementPolicy::LocalOnly)).hasValue());
    ASSERT_TRUE(
        waitForCondition([&]() { return local->callCount() == 1 && last.nextClaimBytes != 0 && !last.admitted; }));
    EXPECT_EQ(1'037'000'000ULL, last.runningClaimsBytes);
    EXPECT_EQ(1, last.localInFlight);

    memoryProbe.setAvailableBytes(12 * GiB);
    const int expected = std::clamp(QThread::idealThreadCount(), 1, 2);
    ASSERT_TRUE(
        waitForCondition([&]() { return last.availableMemoryBytes == 12 * GiB && local->callCount() == expected; }));
    EXPECT_EQ(expected * 1'037'000'000ULL, last.runningClaimsBytes);
    EXPECT_FALSE(last.admitted);
    EXPECT_EQ(expected, last.localInFlight);
    local->release(3);
    ASSERT_TRUE(waitForCondition([&]() { return observation.completed.has_value(); }));
    EXPECT_EQ(3, observation.completed->report.succeededCount);
    EXPECT_EQ(expected, local->maximumActive());
}

}  // namespace
}  // namespace flexraw::core::orchestration
