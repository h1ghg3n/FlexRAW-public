#include <limits>
#include <memory>
#include <stdexcept>
#include <utility>
#include <vector>

#include <QSettings>
#include <QTemporaryDir>

#include <gtest/gtest.h>

#include "../support/test_path_identity_service.h"
#include "export_orchestrator.h"
#include "export_pipeline.h"
#include "preview_pipeline.h"
#include "product_runtime.h"
#include "runtime_preview_resources.h"

namespace flexraw::runtime
{
namespace
{
using namespace core::client;
namespace operation = core::orchestration;

// 목적: 실제 Preview와 File Export를 동일 Runtime pool에 연결
// 입력: 격리 저장 경로와 선택적인 명시 launch override
// 출력: worker보다 늦게 pool을 해제하는 실제 consumer graph
std::unique_ptr<ProductRuntime> sharedRuntime(const QString& path, RuntimeResourceLaunchOverrides overrides = {})
{
    auto resources = std::make_unique<RuntimePreviewResources>(
        std::make_unique<QSettings>(path, QSettings::IniFormat), overrides, true);
    auto preview = std::make_unique<operation::FilePreviewPipeline>(path + ".cache", resources->computePermitPool());
    operation::ExportSchedulingConfiguration configuration;
    configuration.localSlotLimit = resources->localExportSlotLimitForStartup();
    configuration.enforceLocalResourceReserve = false;
    auto exporter = std::make_unique<operation::ExportOrchestrator>(
        std::make_unique<operation::FileExportPipeline>(test::testPathIdentityService(),
                                                        &resources->computePermitPool()),
        nullptr,
        nullptr,
        configuration);
    return std::make_unique<ProductRuntime>(std::move(resources),
                                            std::move(preview),
                                            std::move(exporter),
                                            EditorPersistenceMode::ExplicitOnly,
                                            false,
                                            true);
}

TEST(RuntimeSharedComputeTest, RecommendationUsesLogicalThreadsAndNeverReturnsZero)
{
    for (const auto [threads, expected] :
         std::vector<std::pair<int, int>>{{std::numeric_limits<int>::min(), 1},
                                          {-1, 1},
                                          {0, 1},
                                          {1, 1},
                                          {2, 1},
                                          {4, 3},
                                          {7, 6},
                                          {8, 6},
                                          {32, 30},
                                          {std::numeric_limits<int>::max(), std::numeric_limits<int>::max() - 2}})
    {
        EXPECT_EQ(expected, recommendedManualComputeLimit(threads));
    }
}

TEST(RuntimeSharedComputeTest, ReportsOneSharedCapAndIndependentLocalImageLimit)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    auto runtime = sharedRuntime(directory.filePath("runtime.ini"));
    const auto loaded = runtime->resourceSettingsClient()->resourceSettings();
    ASSERT_TRUE(loaded.hasValue());
    const auto& cpu = loaded.value().cpuComputePermitsApplication;
    EXPECT_EQ(cpu.appliedValue, 1U);
    EXPECT_EQ(cpu.scopes,
              (std::vector<ResourceSettingsScope>{ResourceSettingsScope::DesktopPreview,
                                                  ResourceSettingsScope::LocalExport}));
    ASSERT_TRUE(cpu.manualRange);
    EXPECT_EQ(cpu.manualRange->minimum, 1U);
    EXPECT_EQ(cpu.manualRange->maximum, static_cast<unsigned>(std::numeric_limits<int>::max()));
    ASSERT_TRUE(cpu.recommendedManualValue);
    EXPECT_GE(*cpu.recommendedManualValue, cpu.manualRange->minimum);
    EXPECT_LE(*cpu.recommendedManualValue, cpu.manualRange->maximum);
    EXPECT_EQ(loaded.value().activeRendersApplication.appliedValue, 4U);
    EXPECT_EQ(loaded.value().profileApplication.state, ResourceSettingsApplicationState::ConfiguredOnly);
    EXPECT_FALSE(loaded.value().savedChoice.cpuComputePermits.rememberedManualValue);
}

TEST(RuntimeSharedComputeTest, ManualSaveAppliesOnlyAfterRestartAndPreservesBothAxes)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const auto path = directory.filePath("runtime.ini");
    auto runtime = sharedRuntime(path);
    auto choice = runtime->resourceSettingsClient()->resourceSettings().value().savedChoice;
    choice.cpuComputePermits = {ResourceLimitMode::Manual, 3U};
    choice.activeRenders = {ResourceLimitMode::Manual, 2U};
    const auto saved = runtime->resourceSettingsClient()->saveResourceSettings(choice);
    ASSERT_TRUE(saved.hasValue());
    EXPECT_EQ(saved.value().cpuComputePermitsApplication.appliedValue, 1U);
    EXPECT_EQ(saved.value().activeRendersApplication.appliedValue, 4U);
    EXPECT_EQ(saved.value().cpuComputePermitsApplication.state, ResourceSettingsApplicationState::PendingRestart);
    runtime.reset();
    runtime = sharedRuntime(path);
    const auto restarted = runtime->resourceSettingsClient()->resourceSettings();
    ASSERT_TRUE(restarted.hasValue());
    EXPECT_EQ(restarted.value().savedChoice, choice);
    EXPECT_EQ(restarted.value().cpuComputePermitsApplication.appliedValue, 3U);
    EXPECT_EQ(restarted.value().activeRendersApplication.appliedValue, 2U);
    EXPECT_EQ(restarted.value().cpuComputePermitsApplication.state, ResourceSettingsApplicationState::Applied);
}

TEST(RuntimeSharedComputeTest, RejectsMissingComputeConsumerInsteadOfClaimingSharedScope)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    auto resources = std::make_unique<RuntimePreviewResources>(
        std::make_unique<QSettings>(directory.filePath("runtime.ini"), QSettings::IniFormat),
        RuntimeResourceLaunchOverrides{},
        true);
    auto preview =
        std::make_unique<operation::FilePreviewPipeline>(directory.filePath("cache"), resources->computePermitPool());
    auto exporter = std::make_unique<operation::ExportOrchestrator>(
        std::make_unique<operation::FileExportPipeline>(test::testPathIdentityService()), 4);
    EXPECT_THROW((void)ProductRuntime(std::move(resources),
                                      std::move(preview),
                                      std::move(exporter),
                                      EditorPersistenceMode::ExplicitOnly,
                                      false,
                                      true),
                 std::invalid_argument);
}

TEST(RuntimeSharedComputeTest, InvalidManualDoesNotPartlySaveAndAutoKeepsRememberedUint32)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    auto runtime = sharedRuntime(directory.filePath("runtime.ini"));
    const auto baseline = runtime->resourceSettingsClient()->resourceSettings().value().savedChoice;
    auto changed = baseline;
    changed.cpuComputePermits = {ResourceLimitMode::Manual, std::numeric_limits<std::uint32_t>::max()};
    changed.activeRenders = {ResourceLimitMode::Manual, 2U};
    const auto rejected = runtime->resourceSettingsClient()->saveResourceSettings(changed);
    ASSERT_TRUE(rejected.hasError());
    EXPECT_EQ(rejected.error().code, ResourceSettingsErrorCode::InvalidArgument);
    EXPECT_EQ(runtime->resourceSettingsClient()->resourceSettings().value().savedChoice, baseline);
    changed.cpuComputePermits.mode = ResourceLimitMode::Auto;
    const auto saved = runtime->resourceSettingsClient()->saveResourceSettings(changed);
    ASSERT_TRUE(saved.hasValue());
    EXPECT_EQ(saved.value().savedChoice, changed);
    EXPECT_EQ(saved.value().cpuComputePermitsApplication.appliedValue, 1U);
    EXPECT_EQ(saved.value().cpuComputePermitsApplication.state, ResourceSettingsApplicationState::Applied);
}

}  // namespace
}  // namespace flexraw::runtime
