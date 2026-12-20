#include "runtime_preview_resources.h"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <utility>

#include <QSettings>
#include <QThread>

#include "export_orchestrator.h"

namespace flexraw::runtime
{
namespace
{
using namespace core::client;
using CapacityResult = ClientResult<int, ResourceSettingsError>;

// 목적: 한 resource owner의 모든 Auto·추천 계산에 같은 host 관측값 사용
// 입력: 명시 host 관측값 또는 현재 OS에서 사용 가능한 logical thread 수
// 출력: 최소 1로 고정한 process 시작 관측값
int startupLogicalProcessors(std::optional<int> observed) noexcept
{
    return std::max(1, observed ? *observed : QThread::idealThreadCount());
}

// 목적: 사진별 I/O와 계산을 겹치되 동시에 살아 있는 image 수를 제한
// 입력: 시작 시 관측한 양의 logical thread 수
// 출력: 최소 1, 최대 24의 Local Export Auto 상한; memory admission은 별도
int automaticLocalExportLimit(int logicalProcessors) noexcept
{
    // 24는 mixed RAW 69장 측정의 throughput 포화점을 바탕으로 정한 초기 정책입니다.
    return logicalProcessors <= 4 ? 1 : std::min(24, logicalProcessors - 4);
}

// 목적: 저장 표현과 현재 int 기반 pool의 실행 범위를 분리
// 입력: CPU Auto/Manual choice; Auto의 remembered 값은 실행에 사용하지 않음
// 출력: 시작 관측값 기반 Auto 또는 양의 Manual int capacity; silent clamp 없이 typed 오류
[[nodiscard]] CapacityResult resolvePreviewCapacity(const ResourceLimitChoice& choice, int logicalProcessors)
{
    if (!isValidResourceLimitChoice(choice) ||
        (choice.mode == ResourceLimitMode::Manual &&
         *choice.rememberedManualValue > static_cast<std::uint32_t>(std::numeric_limits<int>::max())))
    {
        return CapacityResult::failure(
            {ResourceSettingsErrorCode::InvalidArgument, "Preview CPU Manual limit must fit a positive int."});
    }
    return CapacityResult::success(choice.mode == ResourceLimitMode::Auto
                                       ? recommendedManualComputeLimit(logicalProcessors)
                                       : static_cast<int>(*choice.rememberedManualValue));
}

// 목적: Local active-render 설정의 저장 표현과 실행 가능한 int 상한을 구분
// 입력: Auto/Manual choice; Auto의 remembered 값은 실행에 사용하지 않음
// 출력: 시작 관측값 기반 Auto 또는 양의 Manual int; silent clamp 없이 typed 오류
[[nodiscard]] CapacityResult resolveLocalExportLimit(const ResourceLimitChoice& choice, int logicalProcessors)
{
    if (!isValidResourceLimitChoice(choice) ||
        (choice.mode == ResourceLimitMode::Manual &&
         *choice.rememberedManualValue > static_cast<std::uint32_t>(std::numeric_limits<int>::max())))
    {
        return CapacityResult::failure(
            {ResourceSettingsErrorCode::InvalidArgument, "Local Export Manual limit must fit a positive int."});
    }
    return CapacityResult::success(choice.mode == ResourceLimitMode::Auto
                                       ? automaticLocalExportLimit(logicalProcessors)
                                       : static_cast<int>(*choice.rememberedManualValue));
}

// 목적: Composition startup에서 실패한 설정을 정상 적용값으로 대체하지 않음
// 입력: 생성 시 시작 선택을 이미 고정한 설정 owner
// 출력: 검증된 capacity; bootstrap의 기존 예외 처리 경로로 전달할 오류
[[nodiscard]] int startupPreviewCapacity(RuntimeResourceSettings& settings, int logicalProcessors)
{
    const auto loaded = settings.resourceSettings();
    if (loaded.hasError() || !loaded.value().startupEffectiveChoice)
    {
        throw std::runtime_error("Desktop Preview resource settings could not be loaded.");
    }
    const auto capacity =
        resolvePreviewCapacity(loaded.value().startupEffectiveChoice->cpuComputePermits, logicalProcessors);
    if (capacity.hasError())
    {
        throw std::invalid_argument(capacity.error().technicalMessage);
    }
    return capacity.value();
}
}  // namespace

// 목적: 수동 추천값에 logical thread 여유 1 또는 2를 반영
// 입력: availableLogicalProcessors — OS에 사용 가능한 logical processor 수
// 출력: 물리 core 예약을 뜻하지 않는 최소 1의 추천 상한
int recommendedManualComputeLimit(int availableLogicalProcessors) noexcept
{
    return availableLogicalProcessors <= 1 ? 1 : availableLogicalProcessors - (availableLogicalProcessors >= 8 ? 2 : 1);
}

// 목적: 설정보다 나중에 생성하고 먼저 파괴할 Preview pool 구성
// 입력: 전용 저장 객체와 field별 launch override
// 출력: 아직 consumer가 연결되지 않은 Runtime resource owner
RuntimePreviewResources::RuntimePreviewResources(std::unique_ptr<QSettings> settings,
                                                 RuntimeResourceLaunchOverrides overrides,
                                                 bool shareLocalExportCompute,
                                                 std::optional<int> availableLogicalProcessors)
    : m_availableLogicalProcessors(startupLogicalProcessors(availableLogicalProcessors)),
      m_settings(std::move(settings), std::move(overrides)),
      m_computePermitPool(startupPreviewCapacity(m_settings, m_availableLogicalProcessors), shareLocalExportCompute),
      m_shareLocalExportCompute(shareLocalExportCompute)
{}

// 목적: 정상 consumer 종료 뒤 resource member를 역순 해제
// 입력: 없음
// 출력: pool 종료 후 저장소 해제
RuntimePreviewResources::~RuntimePreviewResources() = default;

// 목적: 실제 pipeline과 startup snapshot에 동일한 pool 연결
// 입력: 없음
// 출력: owner lifetime에 종속된 pool 참조
core::orchestration::ComputePermitPool& RuntimePreviewResources::computePermitPool() noexcept
{
    return m_computePermitPool;
}

// 목적: 저장 후 변경값이 아닌 생성 시 고정한 active-render 의도를 실제 구성에 전달
// 입력: 없음
// 출력: 유효한 Local 상한 또는 bootstrap 오류
int RuntimePreviewResources::localExportSlotLimitForStartup()
{
    const auto loaded = m_settings.resourceSettings();
    if (loaded.hasError() || !loaded.value().startupEffectiveChoice)
    {
        throw std::runtime_error("Local Export resource settings could not be loaded.");
    }
    const auto limit =
        resolveLocalExportLimit(loaded.value().startupEffectiveChoice->activeRenders, m_availableLogicalProcessors);
    if (limit.hasError())
    {
        throw std::invalid_argument(limit.error().technicalMessage);
    }
    return limit.value();
}

// 목적: 실제 Orchestrator에 반영하지 않은 설정을 Applied로 표시하지 않음
// 입력: Runtime-owned ExportOrchestrator
// 출력: 일치하는 시작 Local 상한을 보존하거나 구성 오류
void RuntimePreviewResources::confirmLocalExportConsumer(const core::orchestration::ExportOrchestrator& exporter)
{
    const int actual = exporter.configuredLocalSlotLimit();
    if (actual != localExportSlotLimitForStartup() ||
        (m_shareLocalExportCompute && exporter.localComputePermitPool() != &m_computePermitPool))
    {
        throw std::invalid_argument("Local Export authority must use the startup resource limit.");
    }
    m_localExportLimit = actual;
}

// 목적: ProductRuntime의 consumer 구성 확인 뒤에만 Applied를 공개
// 입력: 없음
// 출력: 이후 조회의 consumer 연결 상태 갱신
void RuntimePreviewResources::confirmPreviewConsumer() noexcept
{
    m_consumerConnected = true;
}

// 목적: 실제 pool과 같은 override를 재사용한 설정의 차이를 계산
// 입력: 없음
// 출력: 연결한 CPU/Local 필드만 Applied/PendingRestart인 snapshot
RuntimeResourceSettingsResult RuntimePreviewResources::resourceSettings()
{
    auto result = m_settings.resourceSettings();
    if (result.hasError() || !m_consumerConnected)
    {
        return result;
    }
    auto snapshot = result.value();
    const auto projected =
        resolvePreviewCapacity(snapshot.effectiveWithCurrentOverrides.cpuComputePermits, m_availableLogicalProcessors);
    if (projected.hasError())
    {
        return RuntimeResourceSettingsResult::failure(projected.error());
    }
    const int applied = m_computePermitPool.snapshot().capacity;
    snapshot.cpuComputePermitsApplication = {projected.value() == applied
                                                 ? ResourceSettingsApplicationState::Applied
                                                 : ResourceSettingsApplicationState::PendingRestart,
                                             static_cast<std::uint32_t>(applied),
                                             {ResourceSettingsScope::DesktopPreview}};
    snapshot.cpuComputePermitsApplication.manualRange = {1,
                                                         static_cast<std::uint32_t>(std::numeric_limits<int>::max())};
    snapshot.cpuComputePermitsApplication.recommendedManualValue =
        static_cast<std::uint32_t>(recommendedManualComputeLimit(m_availableLogicalProcessors));
    if (m_shareLocalExportCompute && m_localExportLimit)
        snapshot.cpuComputePermitsApplication.scopes.push_back(ResourceSettingsScope::LocalExport);
    return withLocalExportApplication(std::move(snapshot));
}

// 목적: 일시적 admission 감소를 재시작 필요로 오인하지 않는 Local 적용 상태 조립
// 입력: 기반 snapshot
// 출력: 현재 고정 상한과 같은 override 가정의 다음 상한을 비교한 snapshot
RuntimeResourceSettingsResult RuntimePreviewResources::withLocalExportApplication(
    RuntimeResourceSettingsSnapshot snapshot) const
{
    if (m_localExportLimit)
    {
        const auto projected =
            resolveLocalExportLimit(snapshot.effectiveWithCurrentOverrides.activeRenders, m_availableLogicalProcessors);
        if (projected.hasError())
        {
            return RuntimeResourceSettingsResult::failure(projected.error());
        }
        snapshot.activeRendersApplication = {projected.value() == *m_localExportLimit
                                                 ? ResourceSettingsApplicationState::Applied
                                                 : ResourceSettingsApplicationState::PendingRestart,
                                             static_cast<std::uint32_t>(*m_localExportLimit),
                                             {ResourceSettingsScope::LocalExport}};
        snapshot.activeRendersApplication.manualRange = {1,
                                                         static_cast<std::uint32_t>(std::numeric_limits<int>::max())};
        snapshot.activeRendersApplication.recommendedManualValue =
            static_cast<std::uint32_t>(automaticLocalExportLimit(m_availableLogicalProcessors));
    }
    return RuntimeResourceSettingsResult::success(std::move(snapshot));
}

// 목적: atomic persistence를 위임하고 현재 capacity를 보존
// 입력: 저장할 choice; Auto의 큰 remembered 값은 그대로 보존
// 출력: 저장 실패는 기존 상태 유지, 성공은 갱신된 pending/applied 상태
RuntimeResourceSettingsResult RuntimePreviewResources::saveResourceSettings(const RuntimeResourceSettingsChoice& choice)
{
    const auto capacity = resolvePreviewCapacity(choice.cpuComputePermits, m_availableLogicalProcessors);
    if (capacity.hasError())
    {
        return RuntimeResourceSettingsResult::failure(capacity.error());
    }
    if (m_localExportLimit)
    {
        const auto local = resolveLocalExportLimit(choice.activeRenders, m_availableLogicalProcessors);
        if (local.hasError())
        {
            return RuntimeResourceSettingsResult::failure(local.error());
        }
    }
    const auto saved = m_settings.saveResourceSettings(choice);
    return saved.hasError() ? saved : resourceSettings();
}

}  // namespace flexraw::runtime
