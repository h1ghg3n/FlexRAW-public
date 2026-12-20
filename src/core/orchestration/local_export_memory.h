#pragma once

#include <algorithm>
#include <cstdint>
#include <limits>
#include <optional>

#include "system_memory_probe.h"

namespace flexraw::core::orchestration
{

struct LocalExportMemoryDecision
{
    std::uint64_t reserveBytes{0};
    std::uint64_t recoveredBytes{0};
    bool allowed{false};
};

// 목적: 원본 pixel 수를 Local item이 반환할 때까지 유지할 byte 단위 claim으로 변환
// 입력: sourcePixels — header에서 확인한 원본 면적 또는 미확인
// 출력: 최소 256 MiB, 미확인 시 1.75 GiB, 표현 범위를 넘으면 최댓값
[[nodiscard]] constexpr std::uint64_t localExportClaimBytes(std::optional<std::uint64_t> sourcePixels) noexcept
{
    constexpr std::uint64_t MiB = 1ULL << 20;
    // 24~102 MP RAW의 process peak 16.2~16.8 bytes/pixel 측정에 여유를 둔다.
    constexpr std::uint64_t BytesPerPixel = 17;
    constexpr std::uint64_t MinimumClaimBytes = 256 * MiB;
    // 크기 미확인은 약 110 MP에 대응하는 보수적 claim을 사용한다.
    constexpr std::uint64_t UnknownSourceClaimBytes = 1792 * MiB;
    if (!sourcePixels || *sourcePixels == 0)
    {
        return UnknownSourceClaimBytes;
    }
    constexpr auto Maximum = std::numeric_limits<std::uint64_t>::max();
    return *sourcePixels > Maximum / BytesPerPixel ? Maximum
                                                   : std::max(MinimumClaimBytes, *sourcePixels * BytesPerPixel);
}

// 목적: 이미 가용량에서 빠진 resident 증가분을 중복 차감하지 않고 다음 Local item의 시작 여부 판정
// 입력: system — 물리 메모리, baseline/current — 최초 시작 직전과 현재 RSS, running/next — 실행 중 합계와 다음 claim
// 출력: reserve와 보정량, 단독 진행 보장을 포함한 memory 판정
[[nodiscard]] constexpr LocalExportMemoryDecision decideLocalExportMemory(
    std::optional<platform::SystemMemorySnapshot> system,
    std::optional<std::uint64_t> baseline,
    std::optional<std::uint64_t> current,
    std::uint64_t running,
    std::uint64_t next) noexcept
{
    // 25% reserve와 10 GiB 상한은 측정값이 아닌 owner가 승인한 정책값이다.
    constexpr std::uint64_t ReserveLimit = 10ULL << 30;
    const auto reserve = system ? std::min(system->totalBytes / 4, ReserveLimit) : 0;
    const auto recovered = baseline && current && *current > *baseline ? std::min(*current - *baseline, running) : 0;
    // 보정량을 claim 쪽에서 빼면 available + recovered가 표현 범위를 넘는 경우에도 비교할 수 있다.
    const auto outstanding = running - recovered;
    const auto available = system && system->availableBytes > reserve ? system->availableBytes - reserve : 0;
    const bool fits = outstanding <= available && next <= available - outstanding &&
                      next <= std::numeric_limits<std::uint64_t>::max() - running;
    return {reserve, recovered, running == 0 || (system.has_value() && fits)};
}

}  // namespace flexraw::core::orchestration
