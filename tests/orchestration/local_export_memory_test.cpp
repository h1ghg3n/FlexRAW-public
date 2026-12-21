#include <cstdint>
#include <limits>
#include <optional>
#include <utility>

#include <gtest/gtest.h>

#include "local_export_memory.h"

namespace flexraw::core::orchestration
{
namespace
{

constexpr std::uint64_t MiB = 1ULL << 20;
constexpr std::uint64_t GiB = 1024 * MiB;
constexpr std::uint64_t MP = 1'000'000;

TEST(LocalExportMemoryTest, ReservesQuarterOfPhysicalMemoryUpToTenGiB)
{
    for (const auto& [total, reserve] : {std::pair{8, 2}, std::pair{16, 4}, std::pair{32, 8}, std::pair{48, 10}})
    {
        const auto bytes = static_cast<std::uint64_t>(reserve) * GiB;
        platform::SystemMemorySnapshot system{static_cast<std::uint64_t>(total) * GiB, bytes + 2 * GiB};
        const auto exact = decideLocalExportMemory(system, {}, {}, GiB, GiB);
        EXPECT_EQ(bytes, exact.reserveBytes);
        EXPECT_TRUE(exact.allowed);
        --system.availableBytes;
        EXPECT_FALSE(decideLocalExportMemory(system, {}, {}, GiB, GiB).allowed);
    }
}

TEST(LocalExportMemoryTest, ClaimsSourcePixelsWithMinimumAndUnknownFallback)
{
    EXPECT_EQ(256 * MiB, localExportClaimBytes(1));
    EXPECT_EQ(408'000'000U, localExportClaimBytes(24 * MP));
    EXPECT_EQ(714'000'000U, localExportClaimBytes(42 * MP));
    EXPECT_EQ(1'037'000'000U, localExportClaimBytes(61 * MP));
    EXPECT_EQ(1'700'000'000U, localExportClaimBytes(100 * MP));
    EXPECT_EQ(1792 * MiB, localExportClaimBytes(std::nullopt));
    EXPECT_EQ(1792 * MiB, localExportClaimBytes(0));
    constexpr auto Maximum = std::numeric_limits<std::uint64_t>::max();
    EXPECT_EQ(Maximum, localExportClaimBytes(Maximum));
}

TEST(LocalExportMemoryTest, RestoresOnlyResidentGrowthAlreadyExcludedFromAvailable)
{
    const auto claim = localExportClaimBytes(42 * MP);
    constexpr auto Growth = 13 * 512 * MiB;
    const platform::SystemMemorySnapshot system{48 * GiB, 10 * GiB + 14 * claim - Growth};
    const auto exact = decideLocalExportMemory(system, GiB, GiB + Growth, 13 * claim, claim);
    EXPECT_TRUE(exact.allowed);
    EXPECT_EQ(Growth, exact.recoveredBytes);
    EXPECT_FALSE(decideLocalExportMemory(system, GiB, GiB + Growth - 1, 13 * claim, claim).allowed);
    EXPECT_FALSE(decideLocalExportMemory(system, GiB, GiB, 13 * claim, claim).allowed);
    EXPECT_FALSE(decideLocalExportMemory(system, {}, GiB + Growth, 13 * claim, claim).allowed);
    EXPECT_FALSE(decideLocalExportMemory(system, GiB, {}, 13 * claim, claim).allowed);
}

TEST(LocalExportMemoryTest, PreviewCannotRecoverMoreThanTheRunningClaims)
{
    const platform::SystemMemorySnapshot system{16 * GiB, 5 * GiB};
    const auto decision = decideLocalExportMemory(system, GiB, 8 * GiB, 2 * GiB, GiB + 1);
    EXPECT_EQ(2 * GiB, decision.recoveredBytes);
    EXPECT_FALSE(decision.allowed);
    EXPECT_TRUE(decideLocalExportMemory(system, GiB, 8 * GiB, 2 * GiB, GiB).allowed);
}

TEST(LocalExportMemoryTest, MissingSystemOrLowAvailableAllowsOnlyTheFirstItem)
{
    const platform::SystemMemorySnapshot low{8 * GiB, 1};
    const auto falling = decideLocalExportMemory(low, GiB, 0, GiB, GiB);
    EXPECT_EQ(0U, falling.recoveredBytes);
    EXPECT_FALSE(falling.allowed);
    EXPECT_TRUE(decideLocalExportMemory(low, {}, {}, 0, 3 * GiB).allowed);
    EXPECT_TRUE(decideLocalExportMemory({}, {}, {}, 0, GiB).allowed);
    EXPECT_FALSE(decideLocalExportMemory({}, 0, GiB, GiB, GiB).allowed);
}

TEST(LocalExportMemoryTest, LargeClaimsAndRecoveredBytesCannotWrap)
{
    constexpr auto Maximum = std::numeric_limits<std::uint64_t>::max();
    const platform::SystemMemorySnapshot system{Maximum, Maximum};
    EXPECT_FALSE(decideLocalExportMemory(system, {}, {}, Maximum, 1).allowed);
    EXPECT_FALSE(decideLocalExportMemory(system, 0, Maximum, Maximum, GiB).allowed);
    EXPECT_TRUE(decideLocalExportMemory(system, 0, Maximum, GiB, GiB).allowed);
}

}  // namespace
}  // namespace flexraw::core::orchestration
