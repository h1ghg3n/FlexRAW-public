#include <algorithm>
#include <atomic>
#include <chrono>
#include <future>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "compute_permit_pool.h"

namespace flexraw::core::orchestration
{
namespace
{

using namespace std::chrono_literals;

// 목적: 비동기 acquire가 실제 대기 상태에 도달할 때까지 bounded polling
// 입력: pool — 관찰할 permit pool
// 출력: 제한 시간 안에 대기자를 관찰했으면 true
[[nodiscard]] bool waitForAcquisition(const ComputePermitPool& pool)
{
    const auto deadline = std::chrono::steady_clock::now() + 1s;
    while (std::chrono::steady_clock::now() < deadline)
    {
        if (pool.snapshot().waitingAcquisitions > 0)
        {
            return true;
        }
        std::this_thread::sleep_for(1ms);
    }
    return false;
}

TEST(ComputePermitPoolTest, RejectsInvalidCapacityAndRequestBounds)
{
    EXPECT_THROW((void)ComputePermitPool(0), std::invalid_argument);

    ComputePermitPool pool(1);
    const types::CancellationSource cancellation;
    EXPECT_THROW((void)pool.acquireUpTo(0, 1, cancellation.token()), std::invalid_argument);
    EXPECT_THROW((void)pool.acquireUpTo(1, 0, cancellation.token()), std::invalid_argument);
    EXPECT_THROW((void)pool.acquireUpTo(1, 2, cancellation.token()), std::invalid_argument);
    EXPECT_THROW((void)pool.acquireUpTo(2, 2, cancellation.token()), std::invalid_argument);
}

TEST(ComputePermitPoolTest, GrantsAvailableCapacityAndReturnsItWithMovedLease)
{
    ComputePermitPool pool(3);
    const types::CancellationSource cancellation;

    {
        std::optional<ComputePermitLease> first = pool.acquireUpTo(2, 1, cancellation.token());
        ASSERT_TRUE(first.has_value());
        EXPECT_EQ(2, first->permitCount());
        EXPECT_EQ(2, pool.snapshot().permitsInUse);

        ComputePermitLease moved = std::move(*first);
        EXPECT_EQ(2, moved.permitCount());
        EXPECT_EQ(0, first->permitCount());
    }

    const ComputeCapacitySnapshot snapshot = pool.snapshot();
    EXPECT_EQ(0, snapshot.permitsInUse);
    EXPECT_EQ(2, snapshot.permitHighWater);
}

TEST(ComputePermitPoolTest, WaitingAcquireContinuesAfterLeaseRelease)
{
    ComputePermitPool pool(1);
    const types::CancellationSource cancellation;
    std::optional<ComputePermitLease> held = pool.acquireUpTo(1, 1, cancellation.token());
    ASSERT_TRUE(held.has_value());
    std::promise<bool> completed;
    std::future<bool> result = completed.get_future();

    std::jthread waiter([&] {
        const std::optional<ComputePermitLease> acquired = pool.acquireUpTo(1, 1, cancellation.token());
        completed.set_value(acquired.has_value());
    });

    if (!waitForAcquisition(pool))
    {
        held.reset();
        waiter.join();
        FAIL() << "Acquire did not enter the waiting state.";
    }
    held.reset();
    const std::future_status status = result.wait_for(1s);
    if (status != std::future_status::ready)
    {
        pool.close();
        waiter.join();
        FAIL() << "Released permit did not wake the waiting acquire.";
    }
    EXPECT_TRUE(result.get());
}

TEST(ComputePermitPoolTest, CancellationStopsWaitingAcquireWithoutConsumingCapacity)
{
    ComputePermitPool pool(1);
    const types::CancellationSource holderCancellation;
    std::optional<ComputePermitLease> held = pool.acquireUpTo(1, 1, holderCancellation.token());
    ASSERT_TRUE(held.has_value());
    types::CancellationSource waitingCancellation;
    std::promise<bool> completed;
    std::future<bool> result = completed.get_future();

    std::jthread waiter([&] {
        const std::optional<ComputePermitLease> acquired = pool.acquireUpTo(1, 1, waitingCancellation.token());
        completed.set_value(acquired.has_value());
    });

    if (!waitForAcquisition(pool))
    {
        waitingCancellation.requestCancellation();
        held.reset();
        waiter.join();
        FAIL() << "Acquire did not enter the waiting state.";
    }
    waitingCancellation.requestCancellation();
    const std::future_status status = result.wait_for(1s);
    if (status != std::future_status::ready)
    {
        pool.close();
        waiter.join();
        FAIL() << "Cancellation did not wake the waiting acquire.";
    }
    EXPECT_FALSE(result.get());
    EXPECT_EQ(1, pool.snapshot().permitsInUse);
}

TEST(ComputePermitPoolTest, CloseWakesWaiterAndRejectsLaterAcquire)
{
    ComputePermitPool pool(1);
    const types::CancellationSource cancellation;
    std::optional<ComputePermitLease> held = pool.acquireUpTo(1, 1, cancellation.token());
    ASSERT_TRUE(held.has_value());
    std::promise<bool> completed;
    std::future<bool> result = completed.get_future();

    std::jthread waiter([&] {
        const std::optional<ComputePermitLease> acquired = pool.acquireUpTo(1, 1, cancellation.token());
        completed.set_value(acquired.has_value());
    });

    if (!waitForAcquisition(pool))
    {
        pool.close();
        waiter.join();
        FAIL() << "Acquire did not enter the waiting state.";
    }
    pool.close();
    ASSERT_EQ(std::future_status::ready, result.wait_for(1s));
    EXPECT_FALSE(result.get());
    EXPECT_FALSE(pool.acquireUpTo(1, 1, cancellation.token()).has_value());
    EXPECT_TRUE(pool.snapshot().closed);
}

// 목적: 두 workload가 실제 queue에 도착했는지 bounded 확인
// 입력: pool — 같은 mutex로 snapshot을 읽는 budget
// 출력: 두 종류 모두 대기 중이면 true
bool waitForBothWorkloads(const ComputePermitPool& pool)
{
    const auto deadline = std::chrono::steady_clock::now() + 2s;
    while (std::chrono::steady_clock::now() < deadline)
    {
        const auto state = pool.snapshot();
        if (state.waitingPreviewAcquisitions && state.waitingLocalExportAcquisitions)
            return true;
        std::this_thread::yield();
    }
    return false;
}

TEST(SharedComputePermitTest, ContendedSharesRoundUpPreviewAndPreserveTotal)
{
    for (const int capacity : {2, 3, 4, 7, 8, 30})
    {
        ComputePermitPool pool(capacity, true);
        const types::CancellationSource cancellation;
        auto held = pool.acquireUpTo(capacity, 1, cancellation.token());
        auto preview = std::async(std::launch::async, [&] {
            return pool.acquireUpTo(capacity, 1, cancellation.token(), ComputeWorkload::Preview);
        });
        auto exporter = std::async(std::launch::async, [&] {
            return pool.acquireUpTo(capacity, 1, cancellation.token(), ComputeWorkload::LocalExport);
        });
        if (!waitForBothWorkloads(pool))
        {
            pool.close();
            FAIL() << "Both consumers did not wait.";
        }
        held.reset();
        if (preview.wait_for(2s) != std::future_status::ready || exporter.wait_for(2s) != std::future_status::ready)
        {
            pool.close();
            FAIL() << "Shares did not make progress.";
        }
        auto p = preview.get();
        auto e = exporter.get();
        ASSERT_TRUE(p && e);
        const int previewShare = std::min(capacity - 1, capacity / 4 + (capacity % 4 ? 1 : 0));
        EXPECT_EQ(previewShare, p->permitCount());
        EXPECT_EQ(capacity - previewShare, e->permitCount());
        EXPECT_EQ(capacity, pool.snapshot().permitsInUse);
        EXPECT_EQ(capacity, pool.snapshot().permitHighWater);
        p.reset();
        e.reset();
        EXPECT_EQ(0, pool.snapshot().permitsInUse);
        EXPECT_EQ(0, pool.snapshot().previewPermitsInUse);
        EXPECT_EQ(0, pool.snapshot().localExportPermitsInUse);
    }
}

TEST(SharedComputePermitTest, EitherConsumerBorrowsAllIdleCapacity)
{
    ComputePermitPool pool(8, true);
    const types::CancellationSource cancellation;
    for (const auto workload : {ComputeWorkload::Preview, ComputeWorkload::LocalExport})
    {
        auto lease = pool.acquireUpTo(8, 1, cancellation.token(), workload);
        ASSERT_TRUE(lease);
        EXPECT_EQ(8, lease->permitCount());
    }
    EXPECT_EQ(0, pool.snapshot().permitsInUse);
}

TEST(SharedComputePermitTest, SinglePermitHandsOffToOtherWaitingWorkload)
{
    ComputePermitPool pool(1, true);
    const types::CancellationSource cancellation;
    auto held = pool.acquireUpTo(1, 1, cancellation.token(), ComputeWorkload::Preview);
    auto preview = std::async(std::launch::async,
                              [&] { return pool.acquireUpTo(1, 1, cancellation.token(), ComputeWorkload::Preview); });
    auto exporter = std::async(
        std::launch::async, [&] { return pool.acquireUpTo(1, 1, cancellation.token(), ComputeWorkload::LocalExport); });
    if (!waitForBothWorkloads(pool))
    {
        pool.close();
        FAIL() << "Both consumers did not wait.";
    }
    held.reset();
    if (exporter.wait_for(2s) != std::future_status::ready)
    {
        pool.close();
        FAIL() << "Export starved behind another Preview.";
    }
    auto e = exporter.get();
    EXPECT_EQ(std::future_status::timeout, preview.wait_for(0ms));
    e.reset();
    if (preview.wait_for(2s) != std::future_status::ready)
    {
        pool.close();
        FAIL() << "Preview did not resume.";
    }
    EXPECT_TRUE(preview.get());
    EXPECT_EQ(0, pool.snapshot().permitsInUse);
}

TEST(SharedComputePermitTest, CancelledWaitDoesNotReturnRunningLeaseEarly)
{
    ComputePermitPool pool(1, true);
    const types::CancellationSource running;
    types::CancellationSource waiting;
    auto lease = pool.acquireUpTo(1, 1, running.token(), ComputeWorkload::LocalExport);
    auto preview = std::async(std::launch::async,
                              [&] { return pool.acquireUpTo(1, 1, waiting.token(), ComputeWorkload::Preview); });
    if (!waitForAcquisition(pool))
    {
        pool.close();
        FAIL() << "Preview did not wait.";
    }
    waiting.requestCancellation();
    if (preview.wait_for(2s) != std::future_status::ready)
    {
        pool.close();
        FAIL() << "Cancelled waiter did not return.";
    }
    EXPECT_FALSE(preview.get());
    EXPECT_EQ(1, pool.snapshot().localExportPermitsInUse);
    EXPECT_EQ(0, pool.snapshot().waitingPreviewAcquisitions);
    lease.reset();
    EXPECT_EQ(0, pool.snapshot().permitsInUse);
}

TEST(SharedComputePermitTest, RepeatedMixedConsumersNeverExceedCapacity)
{
    ComputePermitPool pool(4, true);
    const types::CancellationSource cancellation;
    std::atomic<int> active{0};
    std::atomic<int> violations{0};
    std::vector<std::jthread> threads;
    for (int index = 0; index < 8; ++index)
    {
        threads.emplace_back([&, index] {
            const auto workload = index % 2 ? ComputeWorkload::Preview : ComputeWorkload::LocalExport;
            for (int iteration = 0; iteration < 100; ++iteration)
            {
                auto lease = pool.acquireUpTo(1, 1, cancellation.token(), workload);
                if (!lease)
                    break;
                if (++active > 4)
                    ++violations;
                std::this_thread::yield();
                --active;
            }
        });
    }
    threads.clear();
    EXPECT_EQ(0, violations.load());
    EXPECT_EQ(0, pool.snapshot().permitsInUse);
    EXPECT_LE(pool.snapshot().permitHighWater, 4);
    EXPECT_EQ(0, pool.snapshot().waitingAcquisitions);
}

TEST(SharedComputePermitTest, MoveAndCloseKeepRunningClassifiedLeaseUntilPhysicalReturn)
{
    ComputePermitPool pool(4, true);
    const types::CancellationSource cancellation;
    {
        auto preview = pool.acquireUpTo(2, 1, cancellation.token(), ComputeWorkload::Preview);
        auto exporter = pool.acquireUpTo(1, 1, cancellation.token(), ComputeWorkload::LocalExport);
        ASSERT_TRUE(preview && exporter);
        ComputePermitLease moved = std::move(*preview);
        EXPECT_EQ(2, pool.snapshot().previewPermitsInUse);
        moved = std::move(*exporter);
        EXPECT_EQ(0, pool.snapshot().previewPermitsInUse);
        EXPECT_EQ(1, pool.snapshot().localExportPermitsInUse);
        pool.close();
        EXPECT_TRUE(pool.snapshot().closed);
        EXPECT_FALSE(pool.acquireUpTo(1, 1, cancellation.token(), ComputeWorkload::Preview));
        EXPECT_EQ(1, pool.snapshot().permitsInUse);
    }
    EXPECT_EQ(0, pool.snapshot().permitsInUse);
    EXPECT_EQ(0, pool.snapshot().localExportPermitsInUse);
}

}  // namespace
}  // namespace flexraw::core::orchestration
