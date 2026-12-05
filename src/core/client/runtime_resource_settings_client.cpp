#include "runtime_resource_settings_client.h"

namespace flexraw::core::client
{

bool isValidRuntimePerformanceProfile(const RuntimePerformanceProfile profile) noexcept
{
    switch (profile)
    {
    case RuntimePerformanceProfile::Responsive:
    case RuntimePerformanceProfile::Balanced:
    case RuntimePerformanceProfile::RenderPriority:
    case RuntimePerformanceProfile::PreviewPriority:
        return true;
    }
    return false;
}

bool isValidResourceLimitChoice(const ResourceLimitChoice& choice) noexcept
{
    if (choice.mode != ResourceLimitMode::Auto && choice.mode != ResourceLimitMode::Manual)
    {
        return false;
    }
    if (choice.rememberedManualValue.has_value() && *choice.rememberedManualValue < ResourceManualValueMinimum)
    {
        return false;
    }
    return choice.mode == ResourceLimitMode::Auto || choice.rememberedManualValue.has_value();
}

bool isValidRuntimeResourceSettingsChoice(const RuntimeResourceSettingsChoice& choice) noexcept
{
    return isValidRuntimePerformanceProfile(choice.profile) && isValidResourceLimitChoice(choice.cpuComputePermits) &&
           isValidResourceLimitChoice(choice.activeRenders);
}

}  // namespace flexraw::core::client
