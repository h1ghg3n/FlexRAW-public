#pragma once

#include <memory>
#include <optional>

#include "compute_permit_pool.h"
#include "runtime_resource_settings.h"

namespace flexraw::core::orchestration
{
class ExportOrchestrator;
}

namespace flexraw::runtime
{

class ProductRuntime;

// 목적: 감지한 logical thread 수로 수동 입력의 초기 추천값 계산
// 입력: availableLogicalProcessors — Runtime이 공통 Qt 조회에서 얻은 수
// 출력: 최소 1, N<8에서는 N−1, N>=8에서는 N−2; 저장된 Manual 값은 변경하지 않음
[[nodiscard]] int recommendedManualComputeLimit(int availableLogicalProcessors) noexcept;

class RuntimePreviewResources final : public core::client::IRuntimeResourceSettingsClient
{
public:
    // 목적: 시작 설정을 검증하고 기존 Preview 계산 pool과 저장소를 함께 소유
    // 입력: 설정 ownership, launch override, shared 연결과 optional host logical thread 관측값
    // 출력: 시작 시 logical thread 관측으로 계산한 Auto 또는 지원되는 Manual capacity; 오류는 startup 예외
    explicit RuntimePreviewResources(std::unique_ptr<QSettings> settings,
                                     core::client::RuntimeResourceLaunchOverrides overrides = {},
                                     bool shareLocalExportCompute = false,
                                     std::optional<int> availableLogicalProcessors = std::nullopt);

    // 목적: Preview consumer 종료 뒤 pool과 설정 저장소 정리
    // 입력: 없음
    // 출력: 보유 중인 resource ownership 해제
    ~RuntimePreviewResources() override;

    // 목적: Composition이 실제 FilePreviewPipeline에 같은 pool을 주입
    // 입력: 없음
    // 출력: 이 owner보다 먼저 종료해야 하는 consumer가 빌리는 pool
    [[nodiscard]] core::orchestration::ComputePermitPool& computePermitPool() noexcept;

    // 목적: Local consumer를 구성하는 Composition이 시작 active-render 상한을 해석
    // 입력: 없음
    // 출력: 시작 시 계산한 Auto 또는 지원되는 Manual 상한; 미지원 시작값은 예외
    [[nodiscard]] int localExportSlotLimitForStartup();

    // 목적: 저장 의도와 실제 연결된 Preview/Local 상한 및 재시작 필요 상태 구분
    // 입력: 없음
    // 출력: 연결한 consumer scope만 Applied/PendingRestart인 snapshot
    [[nodiscard]] core::client::RuntimeResourceSettingsResult resourceSettings() override;

    // 목적: 연결한 consumer의 실행 가능 choice를 저장하되 현재 상한은 변경하지 않음
    // 입력: 독립적인 세 필드의 사용자 choice
    // 출력: 저장 후 적용 snapshot 또는 validation/persistence 오류
    [[nodiscard]] core::client::RuntimeResourceSettingsResult saveResourceSettings(
        const core::client::RuntimeResourceSettingsChoice& choice) override;

private:
    friend class ProductRuntime;

    // 목적: ProductRuntime이 실제 Preview consumer graph 구성을 확인
    // 입력: 없음
    // 출력: 이후 snapshot에서 실제 pool capacity와 scope 공개
    void confirmPreviewConsumer() noexcept;

    // 목적: 실제 Export owner의 고정 상한과 시작 설정 일치 확인
    // 입력: 동일 Runtime으로 ownership이 전달된 ExportOrchestrator
    // 출력: 일치한 LocalExport scope만 적용 상태 공개; 불일치는 programming error
    void confirmLocalExportConsumer(const core::orchestration::ExportOrchestrator& exporter);

    // 목적: 순간 가용 자원이 아닌 실제 고정 Local 상한으로 적용 상태 계산
    // 입력: CPU 처리 결과를 포함한 설정 snapshot
    // 출력: Local 미연결이면 ConfiguredOnly, 연결되면 Applied/PendingRestart snapshot
    [[nodiscard]] core::client::RuntimeResourceSettingsResult withLocalExportApplication(
        core::client::RuntimeResourceSettingsSnapshot snapshot) const;

    const int m_availableLogicalProcessors;
    RuntimeResourceSettings m_settings;
    core::orchestration::ComputePermitPool m_computePermitPool;
    bool m_consumerConnected{false};
    std::optional<int> m_localExportLimit;
    bool m_shareLocalExportCompute{false};
};

}  // namespace flexraw::runtime
