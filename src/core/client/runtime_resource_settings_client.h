#pragma once

#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <vector>

#include "client_result.h"

namespace flexraw::core::client
{

enum class RuntimePerformanceProfile : std::uint8_t
{
    Responsive,
    Balanced,
    RenderPriority,
    PreviewPriority,
};

enum class ResourceLimitMode : std::uint8_t
{
    Auto,
    Manual,
};

struct ResourceLimitChoice
{
    // Auto는 null 또는 양의 remembered 값, Manual은 양의 값 필수이며 0은 두 mode 모두 거절합니다.
    ResourceLimitMode mode{ResourceLimitMode::Auto};
    std::optional<std::uint32_t> rememberedManualValue;

    bool operator==(const ResourceLimitChoice&) const = default;
};

struct RuntimeResourceSettingsChoice
{
    RuntimePerformanceProfile profile{RuntimePerformanceProfile::Balanced};
    ResourceLimitChoice cpuComputePermits;
    ResourceLimitChoice activeRenders;

    bool operator==(const RuntimeResourceSettingsChoice&) const = default;
};

struct RuntimeResourceLaunchOverrides
{
    std::optional<RuntimePerformanceProfile> profile;
    std::optional<ResourceLimitChoice> cpuComputePermits;
    std::optional<ResourceLimitChoice> activeRenders;
};

enum class ResourceSettingsValueSource : std::uint8_t
{
    Default,
    Saved,
    LaunchOverride,
};

struct ResourceSettingsSources
{
    ResourceSettingsValueSource profile{ResourceSettingsValueSource::Default};
    ResourceSettingsValueSource cpuComputePermits{ResourceSettingsValueSource::Default};
    ResourceSettingsValueSource activeRenders{ResourceSettingsValueSource::Default};
};

struct ResourceSettingsStoredFields
{
    // 물리적 key 존재가 아니라 검증 후 saved source로 채택된 필드입니다. 손상된 필드는 warning과 false로 표현합니다.
    bool profile{false};
    bool cpuComputePermits{false};
    bool activeRenders{false};
};

enum class ResourceSettingsField : std::uint8_t
{
    Payload,
    Profile,
    CpuComputePermits,
    ActiveRenders,
};

struct ResourceSettingsFallbackWarning
{
    // 조회는 repair하지 않습니다. 명시적 save 성공 시 경고가 제거되며 실패 시 이전 저장값을 보존합니다.
    ResourceSettingsField field{ResourceSettingsField::Payload};
    ResourceSettingsValueSource fallbackSource{ResourceSettingsValueSource::Default};
    bool repaired{false};
};

enum class ResourceSettingsApplicationState : std::uint8_t
{
    // Consumer 미연결 상태이며 appliedValue는 없고 scopes도 비어 있어야 합니다. 재시작 적용을 약속하지 않습니다.
    ConfiguredOnly,
    // 후속 consumer에서만 사용합니다. 현재 적용값/scope를 보존하며 확정된 다음 effective 값의 변경을 표시합니다.
    // Saved 변경이 launch override에 가려져 effective가 같으면 PendingRestart로 판단하지 않습니다.
    PendingRestart,
    // Consumer가 확인한 appliedValue와 비어 있지 않은 scopes가 있어야 합니다.
    Applied,
};

enum class ResourceSettingsScope : std::uint8_t
{
    DesktopPreview,
    LocalExport,
    Worker,
};

struct ResourceManualRange
{
    std::uint32_t minimum{1};
    std::uint32_t maximum{1};
};

struct ResourceCountApplication
{
    ResourceSettingsApplicationState state{ResourceSettingsApplicationState::ConfiguredOnly};
    std::optional<std::uint32_t> appliedValue;
    std::vector<ResourceSettingsScope> scopes;  // 중복 없이 enum 순서로 정렬한 적용 범위입니다.
    // 실제 consumer의 inclusive Manual 실행 범위입니다. absent는 지원 범위 미제공이며 무제한을 뜻하지 않습니다.
    std::optional<ResourceManualRange> manualRange;
    // 범위 안의 권장 초기값입니다. 저장값이나 실제 Auto 적용값을 대체하지 않습니다.
    std::optional<std::uint32_t> recommendedManualValue;
};

struct ResourceProfileApplication
{
    ResourceSettingsApplicationState state{ResourceSettingsApplicationState::ConfiguredOnly};
    std::optional<RuntimePerformanceProfile> appliedValue;
    std::vector<ResourceSettingsScope> scopes;
};

struct RuntimeResourceSettingsSnapshot
{
    RuntimeResourceSettingsChoice savedChoice;
    ResourceSettingsStoredFields storedFields;
    // Owner 생성 시 고정합니다. 시작 시 조회 실패였다면 이후 저장소가 복구돼도 추정값으로 채우지 않습니다.
    std::optional<RuntimeResourceSettingsChoice> startupEffectiveChoice;
    std::optional<ResourceSettingsSources> startupSources;
    // 현재 override를 재사용한다는 가정이며 실제 다음 process의 launch 인자를 예측하지 않습니다.
    RuntimeResourceSettingsChoice effectiveWithCurrentOverrides;
    ResourceSettingsSources effectiveSources;
    ResourceProfileApplication profileApplication;
    ResourceCountApplication cpuComputePermitsApplication;
    ResourceCountApplication activeRendersApplication;
    std::vector<ResourceSettingsFallbackWarning> warnings;
};

enum class ResourceSettingsErrorCode : std::uint8_t
{
    InvalidArgument,
    ReadFailed,
    WriteFailed,
    UnsupportedVersion,
};

struct ResourceSettingsError
{
    ResourceSettingsErrorCode code{ResourceSettingsErrorCode::InvalidArgument};
    std::string technicalMessage;
};

using RuntimeResourceSettingsResult = ClientResult<RuntimeResourceSettingsSnapshot, ResourceSettingsError>;

inline constexpr std::uint32_t ResourceManualValueMinimum = 1;
inline constexpr std::uint32_t ResourceManualValueMaximum = std::numeric_limits<std::uint32_t>::max();

// 목적: profile enum이 현재 계약의 네 선택 중 하나인지 확인
// 입력: profile: 검증할 사용자 선택
// 출력: 알려진 enum이면 true
[[nodiscard]] bool isValidRuntimePerformanceProfile(RuntimePerformanceProfile profile) noexcept;

// 목적: Auto/Manual과 Auto에서도 보존하는 수동 값의 표현 유효성 검사
// 입력: choice: 양의 uint32 수동 값 또는 값 없는 Auto 선택
// 출력: mode가 유효하고 Manual에 양의 값이 있으면 true; hardware 권장 상한은 판단하지 않음
[[nodiscard]] bool isValidResourceLimitChoice(const ResourceLimitChoice& choice) noexcept;

// 목적: 서로 독립적인 두 resource 축과 profile의 저장 가능성 검사
// 입력: choice: 사용자 편집 값만 포함한 설정
// 출력: 모든 필드가 계약을 만족하면 true
[[nodiscard]] bool isValidRuntimeResourceSettingsChoice(const RuntimeResourceSettingsChoice& choice) noexcept;

class IRuntimeResourceSettingsClient
{
public:
    // 목적: concrete Runtime 설정 owner를 올바른 destructor로 정리
    // 입력: 없음
    // 출력: 없음
    virtual ~IRuntimeResourceSettingsClient() = default;

    // 목적: 저장·실행 시작·현재 override 가정과 실제 적용 상태 조회
    // 입력: 없음
    // 출력: neutral snapshot 또는 저장소/override 오류; 조회는 fallback을 영구 저장하지 않음
    [[nodiscard]] virtual RuntimeResourceSettingsResult resourceSettings() = 0;

    // 목적: editable choice만 검증·저장하고 갱신된 snapshot 반환
    // 입력: choice: source/applied 상태와 launch override를 포함하지 않는 사용자 선택
    // 출력: 저장 후 snapshot 또는 오류; startupEffective와 실제 execution authority는 변경하지 않음
    [[nodiscard]] virtual RuntimeResourceSettingsResult saveResourceSettings(
        const RuntimeResourceSettingsChoice& choice) = 0;
};

}  // namespace flexraw::core::client
