#include <cstdint>
#include <limits>

#include <gtest/gtest.h>

#include "runtime_resource_settings_client.h"

namespace flexraw::core::client
{
namespace
{

TEST(RuntimeResourceSettingsContractTest, DefaultsToBalancedWithIndependentAutoLimits)
{
    const RuntimeResourceSettingsChoice choice;
    EXPECT_EQ(RuntimePerformanceProfile::Balanced, choice.profile);
    EXPECT_EQ(ResourceLimitMode::Auto, choice.cpuComputePermits.mode);
    EXPECT_EQ(ResourceLimitMode::Auto, choice.activeRenders.mode);
    EXPECT_FALSE(choice.cpuComputePermits.rememberedManualValue.has_value());
    EXPECT_FALSE(choice.activeRenders.rememberedManualValue.has_value());
    EXPECT_TRUE(isValidRuntimeResourceSettingsChoice(choice));
}

TEST(RuntimeResourceSettingsContractTest, ValidatesAllProfilesAndPositiveManualRepresentation)
{
    for (const auto profile : {RuntimePerformanceProfile::Responsive,
                               RuntimePerformanceProfile::Balanced,
                               RuntimePerformanceProfile::RenderPriority,
                               RuntimePerformanceProfile::PreviewPriority})
    {
        EXPECT_TRUE(isValidRuntimePerformanceProfile(profile));
    }
    EXPECT_FALSE(isValidRuntimePerformanceProfile(static_cast<RuntimePerformanceProfile>(255)));
    EXPECT_TRUE(isValidResourceLimitChoice({ResourceLimitMode::Manual, 1}));
    EXPECT_TRUE(isValidResourceLimitChoice({ResourceLimitMode::Manual, std::numeric_limits<std::uint32_t>::max()}));
    EXPECT_FALSE(isValidResourceLimitChoice({ResourceLimitMode::Manual, std::nullopt}));
    EXPECT_FALSE(isValidResourceLimitChoice({ResourceLimitMode::Manual, 0}));
    EXPECT_FALSE(isValidResourceLimitChoice({ResourceLimitMode::Auto, 0}));
    EXPECT_FALSE(isValidResourceLimitChoice({static_cast<ResourceLimitMode>(255), 1}));
}

TEST(RuntimeResourceSettingsContractTest, PreservesSeparateRememberedManualValuesInAuto)
{
    RuntimeResourceSettingsChoice choice;
    choice.cpuComputePermits = {ResourceLimitMode::Auto, 12};
    choice.activeRenders = {ResourceLimitMode::Manual, 3};
    EXPECT_TRUE(isValidRuntimeResourceSettingsChoice(choice));
    choice.cpuComputePermits.mode = ResourceLimitMode::Manual;
    EXPECT_TRUE(isValidRuntimeResourceSettingsChoice(choice));
    EXPECT_EQ(12U, choice.cpuComputePermits.rememberedManualValue);
    EXPECT_EQ(3U, choice.activeRenders.rememberedManualValue);
}

}  // namespace
}  // namespace flexraw::core::client
