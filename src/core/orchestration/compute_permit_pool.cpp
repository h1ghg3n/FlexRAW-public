#include "compute_permit_pool.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <exception>
#include <mutex>
#include <stdexcept>
#include <utility>

namespace flexraw::core::orchestration
{

namespace
{

constexpr auto CancellationPollInterval = std::chrono::milliseconds(5);
constexpr int PreviewShareDivisor = 4;

}  // namespace

struct ComputePermitState
{
    // 목적: immutable compute capacity와 비어 있는 runtime accounting 상태 초기화
    // 입력: initialCapacity — pool의 고정 permit 상한
    // 출력: 신규 process-local accounting 상태
    explicit ComputePermitState(int initialCapacity, bool sharing) : capacity(initialCapacity), shared(sharing) {}

    std::mutex mutex;
    std::condition_variable available;
    int capacity{0};
    int permitsInUse{0};
    int permitHighWater{0};
    int waitingAcquisitions{0};
    bool closed{false};
    bool shared{false};
    std::array<int, 3> used{};
    std::array<int, 3> waiting{};
    ComputeWorkload lastGranted{ComputeWorkload::Unclassified};
};

namespace
{
// 목적: mutex 보유 상태에서 경합 entitlement와 미사용 몫 대여를 함께 계산
// 입력: state — 현재 accounting, workload — 요청 종류
// 출력: 기존 lease를 회수하지 않고 지금 발급 가능한 permit 수
int availableFor(const ComputePermitState& state, ComputeWorkload workload)
{
    const int available = state.capacity - state.permitsInUse;
    if (!state.shared || workload == ComputeWorkload::Unclassified)
    {
        return available;
    }
    const auto other = workload == ComputeWorkload::Preview ? ComputeWorkload::LocalExport : ComputeWorkload::Preview;
    const auto otherIndex = static_cast<std::size_t>(other);
    if (state.waiting[otherIndex] == 0)
    {
        return available;
    }
    if (state.capacity == 1)
    {
        return state.lastGranted == workload ? 0 : available;
    }
    const int previewShare = std::min(
        state.capacity - 1, state.capacity / PreviewShareDivisor + (state.capacity % PreviewShareDivisor != 0 ? 1 : 0));
    const int otherShare = other == ComputeWorkload::Preview ? previewShare : state.capacity - previewShare;
    return std::max(0, available - std::max(0, otherShare - state.used[otherIndex]));
}

// 목적: 대기 종료를 전체와 workload accounting에 정확히 한 번 반영
// 입력: state — mutex로 보호된 상태, workload — 종료할 대기 종류
// 출력: 두 대기 counter 감소 및 다른 대기자 재평가
void finishWaiting(ComputePermitState& state, ComputeWorkload workload)
{
    --state.waitingAcquisitions;
    --state.waiting[static_cast<std::size_t>(workload)];
    state.available.notify_all();
}
}  // namespace

ComputePermitLease::ComputePermitLease(std::shared_ptr<ComputePermitState> state,
                                       int permitCount,
                                       ComputeWorkload workload)
    : m_state(std::move(state)), m_permitCount(permitCount), m_workload(workload)
{}

ComputePermitLease::~ComputePermitLease()
{
    release();
}

ComputePermitLease::ComputePermitLease(ComputePermitLease&& other) noexcept
    : m_state(std::move(other.m_state)),
      m_permitCount(std::exchange(other.m_permitCount, 0)),
      m_workload(other.m_workload)
{}

ComputePermitLease& ComputePermitLease::operator=(ComputePermitLease&& other) noexcept
{
    if (this != &other)
    {
        release();
        m_state = std::move(other.m_state);
        m_permitCount = std::exchange(other.m_permitCount, 0);
        m_workload = other.m_workload;
    }
    return *this;
}

int ComputePermitLease::permitCount() const noexcept
{
    return m_permitCount;
}

void ComputePermitLease::release() noexcept
{
    if (m_state == nullptr || m_permitCount == 0)
    {
        return;
    }

    {
        const std::lock_guard lock(m_state->mutex);
        if (m_state->permitsInUse < m_permitCount)
        {
            std::terminate();
        }
        m_state->permitsInUse -= m_permitCount;
        m_state->used[static_cast<std::size_t>(m_workload)] -= m_permitCount;
    }

    m_state->available.notify_all();
    m_state.reset();
    m_permitCount = 0;
}

ComputePermitPool::ComputePermitPool(int capacity, bool sharePreviewAndExport)
{
    if (capacity <= 0)
    {
        throw std::invalid_argument("ComputePermitPool capacity must be positive.");
    }
    m_state = std::make_shared<ComputePermitState>(capacity, sharePreviewAndExport);
}

ComputePermitPool::~ComputePermitPool()
{
    close();
}

std::optional<ComputePermitLease> ComputePermitPool::acquireUpTo(int desiredPermits,
                                                                 int minimumPermits,
                                                                 const types::CancellationToken& cancellationToken,
                                                                 ComputeWorkload workload)
{
    if (desiredPermits <= 0 || minimumPermits <= 0 || minimumPermits > desiredPermits ||
        static_cast<unsigned>(workload) > static_cast<unsigned>(ComputeWorkload::LocalExport) ||
        (workload != ComputeWorkload::Unclassified && minimumPermits != 1))
    {
        throw std::invalid_argument("Compute permit request bounds are invalid.");
    }

    const std::shared_ptr<ComputePermitState> state = m_state;
    if (minimumPermits > state->capacity)
    {
        throw std::invalid_argument("Minimum compute permit request exceeds pool capacity.");
    }

    std::unique_lock lock(state->mutex);
    ++state->waitingAcquisitions;
    ++state->waiting[static_cast<std::size_t>(workload)];

    try
    {
        while (true)
        {
            if (state->closed || cancellationToken.isCancellationRequested())
            {
                finishWaiting(*state, workload);
                return std::nullopt;
            }

            const int availablePermits = availableFor(*state, workload);
            if (availablePermits >= minimumPermits)
            {
                const int grantedPermits = std::min(desiredPermits, availablePermits);
                state->permitsInUse += grantedPermits;
                state->permitHighWater = std::max(state->permitHighWater, state->permitsInUse);
                state->used[static_cast<std::size_t>(workload)] += grantedPermits;
                state->lastGranted = workload;
                finishWaiting(*state, workload);
                return ComputePermitLease(state, grantedPermits, workload);
            }

            state->available.wait_for(lock, CancellationPollInterval);
        }
    }
    catch (...)
    {
        finishWaiting(*state, workload);
        throw;
    }
}

ComputeCapacitySnapshot ComputePermitPool::snapshot() const
{
    const std::lock_guard lock(m_state->mutex);
    return {
        .capacity = m_state->capacity,
        .permitsInUse = m_state->permitsInUse,
        .permitHighWater = m_state->permitHighWater,
        .waitingAcquisitions = m_state->waitingAcquisitions,
        .closed = m_state->closed,
        .previewPermitsInUse = m_state->used[1],
        .localExportPermitsInUse = m_state->used[2],
        .waitingPreviewAcquisitions = m_state->waiting[1],
        .waitingLocalExportAcquisitions = m_state->waiting[2],
    };
}

void ComputePermitPool::close()
{
    {
        const std::lock_guard lock(m_state->mutex);
        m_state->closed = true;
    }
    m_state->available.notify_all();
}

}  // namespace flexraw::core::orchestration
