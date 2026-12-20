#include <limits>
#include <memory>
#include <optional>
#include <vector>

#include <QApplication>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QGroupBox>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSettings>
#include <QTabWidget>
#include <QTemporaryDir>

#include <gtest/gtest.h>

#include "export_defaults_client.h"
#include "performance_settings_page.h"
#include "qt_catalog_startup_settings_adapter.h"
#include "qt_worker_profile_settings_adapter.h"
#include "settings_dialog.h"

namespace flexraw::ui::settings
{
namespace
{
namespace c = core::client;

class ResourceSettingsFixtureClient final : public c::IRuntimeResourceSettingsClient
{
public:
    // 목적: GUI가 산출하지 않는 Runtime metadata를 fixture 값으로 구성
    // 입력: 없음
    // 출력: 두 연결된 축과 숨겨진 profile을 가진 snapshot
    ResourceSettingsFixtureClient()
    {
        snapshot.savedChoice.profile = c::RuntimePerformanceProfile::RenderPriority;
        snapshot.startupEffectiveChoice = snapshot.savedChoice;
        snapshot.startupSources = c::ResourceSettingsSources{};
        snapshot.effectiveWithCurrentOverrides = snapshot.savedChoice;
        snapshot.cpuComputePermitsApplication = {
            c::ResourceSettingsApplicationState::Applied,
            1,
            {c::ResourceSettingsScope::DesktopPreview, c::ResourceSettingsScope::LocalExport},
            c::ResourceManualRange{1, 32},
            6};
        snapshot.activeRendersApplication = {c::ResourceSettingsApplicationState::Applied,
                                             4,
                                             {c::ResourceSettingsScope::LocalExport},
                                             c::ResourceManualRange{1, 64},
                                             3};
    }
    // 목적: initial read만 세고 immutable snapshot 또는 typed 오류 반환
    // 입력: 없음
    // 출력: fixture 응답
    c::RuntimeResourceSettingsResult resourceSettings() override
    {
        ++loads;
        return readError ? c::RuntimeResourceSettingsResult::failure({*readError, "private resource diagnostic"})
                         : c::RuntimeResourceSettingsResult::success(snapshot);
    }
    // 목적: GUI가 전송한 choice를 기록하고 명시 성공만 baseline에 반영
    // 입력: choice: dialog-local 값
    // 출력: fixture가 지정한 application metadata 또는 write 오류
    c::RuntimeResourceSettingsResult saveResourceSettings(const c::RuntimeResourceSettingsChoice& choice) override
    {
        writes.push_back(choice);
        if (writeError)
            return c::RuntimeResourceSettingsResult::failure({*writeError, "private write diagnostic"});
        snapshot.savedChoice = choice;
        snapshot.storedFields = {true, true, true};
        snapshot.warnings.clear();
        if (snapshot.effectiveSources.cpuComputePermits != c::ResourceSettingsValueSource::LaunchOverride)
        {
            snapshot.effectiveWithCurrentOverrides.cpuComputePermits = choice.cpuComputePermits;
            snapshot.effectiveSources.cpuComputePermits = c::ResourceSettingsValueSource::Saved;
        }
        if (snapshot.effectiveSources.activeRenders != c::ResourceSettingsValueSource::LaunchOverride)
        {
            snapshot.effectiveWithCurrentOverrides.activeRenders = choice.activeRenders;
            snapshot.effectiveSources.activeRenders = c::ResourceSettingsValueSource::Saved;
        }
        return c::RuntimeResourceSettingsResult::success(snapshot);
    }
    c::RuntimeResourceSettingsSnapshot snapshot;
    std::optional<c::ResourceSettingsErrorCode> readError, writeError;
    std::vector<c::RuntimeResourceSettingsChoice> writes;
    int loads{0};
};

class PerformanceExportDefaults final : public c::IExportDefaultsClient
{
public:
    // 목적: 기존 Export page를 실제 SettingsDialog에 조립
    // 입력: 없음
    // 출력: 기본 Export snapshot
    c::ExportDefaultsResult exportDefaults() const override
    {
        return c::ExportDefaultsResult::success({});
    }
    // 목적: Performance 실패 시 후속 저장 차단과 mixed failure 재현
    // 입력: value: Export page 입력
    // 출력: 명시 실패 또는 입력 그대로의 성공
    c::ExportRasterDefaultsResult saveRasterExportDefaults(const c::ExportRasterOptions& value) override
    {
        ++rasterSaves;
        return fail ? c::ExportRasterDefaultsResult::failure(
                          {c::ClientErrorCode::DatabaseError, "private Export diagnostic"})
                    : c::ExportRasterDefaultsResult::success(value);
    }
    // 목적: 기존 Export execution 저장 순서 관찰
    // 입력: value: placement 선택
    // 출력: 입력 그대로의 성공
    c::ExportExecutionDefaultsResult saveExportExecutionDefaults(const c::ExportExecutionDefaults& value) override
    {
        ++executionSaves;
        return c::ExportExecutionDefaultsResult::success(value);
    }
    bool fail{false};
    int rasterSaves{0}, executionSaves{0};
};

class PerformanceSettingsTest : public testing::Test
{
protected:
    // 목적: 사용자 profile 밖의 임시 UI settings와 기존 Worker/General client 구성
    // 입력: 없음
    // 출력: 실제 dialog를 생성할 수 있는 독립 fixture
    void SetUp() override
    {
        ASSERT_TRUE(directory.isValid());
        storage = std::make_unique<QSettings>(directory.filePath(QStringLiteral("ui.ini")), QSettings::IniFormat);
        workers = std::make_unique<QtWorkerProfileSettingsAdapter>(*storage);
        general = std::make_unique<QtCatalogStartupSettingsAdapter>(
            *storage, directory.filePath(QStringLiteral("managed.flexraw-catalog")));
    }
    // 목적: optional capability를 선택한 실제 modal dialog consumer 생성
    // 입력: performance/generalPage: optional client 제공 여부
    // 출력: 공개 widgets로 조작할 dialog
    void open(bool performance = true, bool generalPage = true)
    {
        dialog = std::make_unique<SettingsDialog>(*storage,
                                                  *workers,
                                                  exports,
                                                  nullptr,
                                                  nullptr,
                                                  generalPage ? general.get() : nullptr,
                                                  nullptr,
                                                  performance ? &resources : nullptr);
        dialog->show();
        QApplication::processEvents();
        RecordProperty("devicePixelRatio", dialog->devicePixelRatioF());
    }
    // 목적: public objectName으로 실제 widget 확인
    // 입력: name: stable GUI 이름
    // 출력: dialog-owned widget
    template<typename T> T* widget(const char* name)
    {
        auto* value = dialog->findChild<T*>(QString::fromLatin1(name));
        EXPECT_NE(nullptr, value);
        return value;
    }
    // 목적: 한 축의 Auto/Manual selector를 사용자 선택으로 변경
    // 입력: cpu: 축, mode: 선택할 mode
    // 출력: local draft만 변경
    void mode(bool cpu, c::ResourceLimitMode value)
    {
        auto* combo = widget<QComboBox>(cpu ? "performanceCpuMode" : "performanceLocalMode");
        combo->setCurrentIndex(combo->findData(static_cast<int>(value)));
    }
    // 목적: 실제 OK/Cancel button 경로 사용
    // 입력: button: dialog action
    // 출력: save guard 또는 reject 실행
    void press(QDialogButtonBox::StandardButton button)
    {
        widget<QDialogButtonBox>("settingsDialogButtons")->button(button)->click();
    }
    QTemporaryDir directory;
    ResourceSettingsFixtureClient resources;
    PerformanceExportDefaults exports;
    std::unique_ptr<QSettings> storage;
    std::unique_ptr<QtWorkerProfileSettingsAdapter> workers;
    std::unique_ptr<QtCatalogStartupSettingsAdapter> general;
    std::unique_ptr<SettingsDialog> dialog;
};

TEST_F(PerformanceSettingsTest, DisplaysRuntimeAutoLimitsAndMemoryExplanationWithoutChangingChoice)
{
    resources.snapshot.cpuComputePermitsApplication.appliedValue = 30;
    resources.snapshot.activeRendersApplication.appliedValue = 24;
    resources.snapshot.savedChoice.cpuComputePermits.rememberedManualValue = 47;
    resources.snapshot.savedChoice.activeRenders.rememberedManualValue = 39;
    open();
    EXPECT_EQ(widget<QComboBox>("performanceCpuMode")->currentText(), QStringLiteral("Auto"));
    EXPECT_EQ(widget<QComboBox>("performanceLocalMode")->currentText(), QStringLiteral("Auto"));
    EXPECT_TRUE(widget<QLabel>("performanceCpuApplication")->text().contains(QStringLiteral("30")));
    EXPECT_TRUE(widget<QLabel>("performanceLocalApplication")->text().contains(QStringLiteral("24")));
    EXPECT_TRUE(widget<QLabel>("performanceCpuDescription")->text().contains(QStringLiteral("logical threads")));
    EXPECT_TRUE(widget<QLabel>("performanceLocalDescription")->text().contains(QStringLiteral("resident memory")));
    EXPECT_EQ(widget<QLineEdit>("performanceCpuManual")->text(), QStringLiteral("47"));
    EXPECT_EQ(widget<QLineEdit>("performanceLocalManual")->text(), QStringLiteral("39"));
    press(QDialogButtonBox::Cancel);
    EXPECT_TRUE(resources.writes.empty());
}

TEST_F(PerformanceSettingsTest, OptionalPagePreservesExistingOrderAndObjectNameRestoration)
{
    open(false);
    auto* tabs = widget<QTabWidget>("settingsTabs");
    ASSERT_EQ(4, tabs->count());
    const QStringList expected{QStringLiteral("generalSettingsPage"),
                               QStringLiteral("viewSettingsPage"),
                               QStringLiteral("workerProfilesPage"),
                               QStringLiteral("exportDefaultsPage")};
    for (int i = 0; i < tabs->count(); ++i)
        EXPECT_EQ(expected[i], tabs->widget(i)->objectName());
    EXPECT_EQ(nullptr, dialog->findChild<PerformanceSettingsPage*>());
    press(QDialogButtonBox::Cancel);
    open();
    tabs = widget<QTabWidget>("settingsTabs");
    ASSERT_EQ(5, tabs->count());
    tabs->setCurrentWidget(widget<PerformanceSettingsPage>("performanceSettingsPage"));
    press(QDialogButtonBox::Cancel);
    EXPECT_TRUE(resources.writes.empty());
    open();
    EXPECT_EQ(QStringLiteral("performanceSettingsPage"),
              widget<QTabWidget>("settingsTabs")->currentWidget()->objectName());
    press(QDialogButtonBox::Cancel);
    open(false);
    EXPECT_EQ(QStringLiteral("generalSettingsPage"), widget<QTabWidget>("settingsTabs")->currentWidget()->objectName());
}

TEST_F(PerformanceSettingsTest, UnchangedAndCancelDoNotWriteOrInventAutoRememberedValues)
{
    open();
    EXPECT_EQ(1, resources.loads);
    EXPECT_TRUE(widget<QLineEdit>("performanceCpuManual")->text().isEmpty());
    EXPECT_TRUE(widget<QLineEdit>("performanceLocalManual")->text().isEmpty());
    press(QDialogButtonBox::Ok);
    EXPECT_EQ(QDialog::Accepted, dialog->result());
    EXPECT_TRUE(resources.writes.empty());
    open();
    mode(true, c::ResourceLimitMode::Manual);
    EXPECT_EQ(QStringLiteral("6"), widget<QLineEdit>("performanceCpuManual")->text());
    mode(false, c::ResourceLimitMode::Manual);
    EXPECT_EQ(QStringLiteral("3"), widget<QLineEdit>("performanceLocalManual")->text());
    press(QDialogButtonBox::Cancel);
    EXPECT_TRUE(resources.writes.empty());
    EXPECT_FALSE(resources.snapshot.savedChoice.cpuComputePermits.rememberedManualValue);
    EXPECT_FALSE(resources.snapshot.savedChoice.activeRenders.rememberedManualValue);
}

TEST_F(PerformanceSettingsTest, RuntimeRecommendationsAreOnlyInitialValuesAndAxesAndProfileRemainIndependent)
{
    for (const std::uint32_t recommendation : {1U, 6U, 17U})
    {
        resources.snapshot.cpuComputePermitsApplication.recommendedManualValue = recommendation;
        open();
        mode(true, c::ResourceLimitMode::Manual);
        EXPECT_EQ(QString::number(recommendation), widget<QLineEdit>("performanceCpuManual")->text());
        widget<QLineEdit>("performanceCpuManual")->setText(QStringLiteral("20"));
        mode(false, c::ResourceLimitMode::Manual);
        widget<QLineEdit>("performanceLocalManual")->setText(QStringLiteral("2"));
        press(QDialogButtonBox::Ok);
        ASSERT_FALSE(resources.writes.empty());
        EXPECT_EQ((c::ResourceLimitChoice{c::ResourceLimitMode::Manual, 20}),
                  resources.writes.back().cpuComputePermits);
        EXPECT_EQ((c::ResourceLimitChoice{c::ResourceLimitMode::Manual, 2}), resources.writes.back().activeRenders);
        EXPECT_EQ(c::RuntimePerformanceProfile::RenderPriority, resources.writes.back().profile);
        EXPECT_EQ(nullptr, dialog->findChild<QComboBox*>(QStringLiteral("performanceProfile")));
        resources.snapshot.savedChoice.cpuComputePermits = {};
        resources.snapshot.savedChoice.activeRenders = {};
    }
}

TEST_F(PerformanceSettingsTest, LargeAutoRememberedAndNullAreNotClampedWhenOtherFieldIsSaved)
{
    const auto maximum = std::numeric_limits<std::uint32_t>::max();
    resources.snapshot.savedChoice.cpuComputePermits.rememberedManualValue = maximum;
    open();
    EXPECT_EQ(QString::number(maximum), widget<QLineEdit>("performanceCpuManual")->text());
    mode(true, c::ResourceLimitMode::Manual);
    EXPECT_EQ(QString::number(maximum), widget<QLineEdit>("performanceCpuManual")->text());
    press(QDialogButtonBox::Ok);
    EXPECT_TRUE(dialog->isVisible());
    EXPECT_TRUE(resources.writes.empty());
    mode(true, c::ResourceLimitMode::Auto);
    mode(false, c::ResourceLimitMode::Manual);
    widget<QLineEdit>("performanceLocalManual")->setText(QStringLiteral("2"));
    press(QDialogButtonBox::Ok);
    ASSERT_EQ(1U, resources.writes.size());
    EXPECT_EQ((c::ResourceLimitChoice{c::ResourceLimitMode::Auto, maximum}), resources.writes[0].cpuComputePermits);
    resources.snapshot.savedChoice.cpuComputePermits = {};
    open();
    mode(false, c::ResourceLimitMode::Manual);
    widget<QLineEdit>("performanceLocalManual")->setText(QStringLiteral("3"));
    press(QDialogButtonBox::Ok);
    EXPECT_FALSE(resources.writes.back().cpuComputePermits.rememberedManualValue);
}

TEST_F(PerformanceSettingsTest, ManualRangeAndOverflowErrorsKeepRawInputsAndDoNotSeedMissingRecommendation)
{
    resources.snapshot.cpuComputePermitsApplication.recommendedManualValue.reset();
    open();
    mode(true, c::ResourceLimitMode::Manual);
    EXPECT_TRUE(widget<QLineEdit>("performanceCpuManual")->text().isEmpty());
    for (const auto* invalid : {"", "0", "-1", "1.5", "4294967296", "33", "private"})
    {
        widget<QLineEdit>("performanceCpuManual")->setText(QString::fromLatin1(invalid));
        press(QDialogButtonBox::Ok);
        EXPECT_TRUE(dialog->isVisible());
        EXPECT_EQ(QString::fromLatin1(invalid), widget<QLineEdit>("performanceCpuManual")->text());
        EXPECT_TRUE(resources.writes.empty());
    }
    widget<QLineEdit>("performanceCpuManual")->setText(QStringLiteral("32"));
    press(QDialogButtonBox::Ok);
    ASSERT_EQ(1U, resources.writes.size());
    EXPECT_EQ(32U, *resources.writes.back().cpuComputePermits.rememberedManualValue);
}

TEST_F(PerformanceSettingsTest, AbsentRangeAndInvalidRecommendationAreNotUnlimitedExecutionCapability)
{
    resources.snapshot.cpuComputePermitsApplication.manualRange.reset();
    resources.snapshot.cpuComputePermitsApplication.state = c::ResourceSettingsApplicationState::ConfiguredOnly;
    resources.snapshot.cpuComputePermitsApplication.appliedValue.reset();
    resources.snapshot.cpuComputePermitsApplication.scopes.clear();
    resources.snapshot.activeRendersApplication.recommendedManualValue = 999;
    open();
    EXPECT_FALSE(widget<QComboBox>("performanceCpuMode")->isEnabled());
    EXPECT_TRUE(widget<QLabel>("performanceCpuApplication")->text().contains(QStringLiteral("Configured only")));
    EXPECT_FALSE(widget<QLabel>("performanceCpuApplication")->text().contains(QStringLiteral("Restart")));
    mode(false, c::ResourceLimitMode::Manual);
    EXPECT_TRUE(widget<QLineEdit>("performanceLocalManual")->text().isEmpty());
    EXPECT_EQ(QStringLiteral("Unavailable"), widget<QLabel>("performanceLocalRecommendation")->text());
    press(QDialogButtonBox::Cancel);
    EXPECT_TRUE(resources.writes.empty());
}

TEST_F(PerformanceSettingsTest, SharedScopeStartupOverrideAndAppliedStateAreDisplayedFromOwnerOnly)
{
    resources.snapshot.startupEffectiveChoice->cpuComputePermits = {c::ResourceLimitMode::Manual, 4};
    resources.snapshot.startupSources->cpuComputePermits = c::ResourceSettingsValueSource::LaunchOverride;
    resources.snapshot.effectiveWithCurrentOverrides.cpuComputePermits = {c::ResourceLimitMode::Manual, 4};
    resources.snapshot.effectiveSources.cpuComputePermits = c::ResourceSettingsValueSource::LaunchOverride;
    resources.snapshot.cpuComputePermitsApplication.appliedValue = 4;
    open();
    const auto groups = dialog->findChildren<QGroupBox*>();
    bool shared = false;
    for (const auto* group : groups)
        shared = shared || group->title().contains(QStringLiteral("shared CPU limit"));
    EXPECT_TRUE(shared);
    EXPECT_TRUE(
        widget<QLabel>("performanceCpuScopes")->text().contains(QStringLiteral("Desktop Preview, Local Export")));
    EXPECT_TRUE(
        widget<QLabel>("performanceCpuStartup")->text().contains(QStringLiteral("Manual: 4 (Launch override)")));
    mode(true, c::ResourceLimitMode::Manual);
    widget<QLineEdit>("performanceCpuManual")->setText(QStringLiteral("8"));
    press(QDialogButtonBox::Ok);
    EXPECT_TRUE(
        widget<QLabel>("performanceCpuApplication")->text().contains(QStringLiteral("Current limit: 4 (applied)")));
    EXPECT_FALSE(widget<QLabel>("performanceCpuApplication")->text().contains(QStringLiteral("Restart")));
    EXPECT_TRUE(widget<QLabel>("performanceCpuEffective")->text().contains(QStringLiteral("Manual: 4")));
    EXPECT_EQ(8U, *resources.writes.back().cpuComputePermits.rememberedManualValue);
    open();
    mode(false, c::ResourceLimitMode::Manual);
    resources.snapshot.activeRendersApplication.state = c::ResourceSettingsApplicationState::PendingRestart;
    press(QDialogButtonBox::Ok);
    EXPECT_TRUE(widget<QLabel>("performanceLocalApplication")->text().contains(QStringLiteral("Restart required")));
    EXPECT_TRUE(widget<QLabel>("performanceCpuStartup")->text().contains(QStringLiteral("Manual: 4")));
}

TEST_F(PerformanceSettingsTest, RestartNoticeIsAlwaysVisibleAndSaveStatusNamesPendingRestart)
{
    exports.fail = true;
    open();
    auto* notice = widget<QLabel>("performanceRestartNotice");
    EXPECT_TRUE(notice->text().contains(QStringLiteral("next time Flexraw starts")));
    mode(true, c::ResourceLimitMode::Manual);
    press(QDialogButtonBox::Ok);
    ASSERT_EQ(1U, resources.writes.size());
    EXPECT_EQ(QStringLiteral("Performance settings saved."), widget<QLabel>("performanceStatus")->text());

    resources.snapshot.cpuComputePermitsApplication.state = c::ResourceSettingsApplicationState::PendingRestart;
    mode(true, c::ResourceLimitMode::Auto);
    press(QDialogButtonBox::Ok);
    ASSERT_EQ(2U, resources.writes.size());
    EXPECT_EQ(QStringLiteral("Performance settings saved. Restart Flexraw to apply them."),
              widget<QLabel>("performanceStatus")->text());
    EXPECT_FALSE(notice->isHidden());
}

TEST_F(PerformanceSettingsTest, WriteFailureBlocksOtherPagesAndExplicitRetryPreservesInputs)
{
    resources.writeError = c::ResourceSettingsErrorCode::WriteFailed;
    open();
    mode(true, c::ResourceLimitMode::Manual);
    widget<QLineEdit>("performanceCpuManual")->setText(QStringLiteral("7"));
    auto* generalChoice = widget<QComboBox>("catalogStartupBehaviorComboBox");
    generalChoice->setCurrentIndex(
        generalChoice->findData(static_cast<int>(c::CatalogStartupBehavior::OpenManagedCatalog)));
    press(QDialogButtonBox::Ok);
    EXPECT_TRUE(dialog->isVisible());
    EXPECT_EQ(0, exports.rasterSaves);
    EXPECT_EQ(c::CatalogStartupBehavior::ReopenLastActive, general->catalogStartupSettings().value().behavior);
    EXPECT_EQ(QStringLiteral("7"), widget<QLineEdit>("performanceCpuManual")->text());
    EXPECT_FALSE(widget<QLabel>("performanceStatus")->text().contains(QStringLiteral("private")));
    resources.writeError.reset();
    press(QDialogButtonBox::Ok);
    EXPECT_EQ(QDialog::Accepted, dialog->result());
    ASSERT_EQ(2U, resources.writes.size());
    EXPECT_EQ(resources.writes[0], resources.writes[1]);
}

TEST_F(PerformanceSettingsTest, LaterPageFailureKeepsSuccessfulResourceBaselineAndAvoidsDuplicateWrite)
{
    exports.fail = true;
    open();
    mode(true, c::ResourceLimitMode::Manual);
    press(QDialogButtonBox::Ok);
    EXPECT_TRUE(dialog->isVisible());
    ASSERT_EQ(1U, resources.writes.size());
    EXPECT_TRUE(widget<QLabel>("performanceStatus")->text().contains(QStringLiteral("saved")));
    exports.fail = false;
    press(QDialogButtonBox::Ok);
    EXPECT_EQ(QDialog::Accepted, dialog->result());
    EXPECT_EQ(1U, resources.writes.size());
}

TEST_F(PerformanceSettingsTest, UnsavedAndInvalidInputsAreSeparateFromAppliedStateAfterSuccessfulSave)
{
    exports.fail = true;
    open();
    mode(true, c::ResourceLimitMode::Manual);
    press(QDialogButtonBox::Ok);
    ASSERT_EQ(1U, resources.writes.size());
    ASSERT_TRUE(dialog->isVisible());
    EXPECT_TRUE(widget<QLabel>("performanceStatus")->text().contains(QStringLiteral("saved.")));
    auto* manual = widget<QLineEdit>("performanceCpuManual");
    manual->setText(QStringLiteral("7"));
    EXPECT_EQ(QStringLiteral("Unsaved performance settings."), widget<QLabel>("performanceStatus")->text());
    EXPECT_FALSE(widget<QLabel>("performanceCpuApplication")->text().contains(QStringLiteral("Restart")));
    manual->setText(QStringLiteral("6"));
    EXPECT_EQ(QStringLiteral("No unsaved performance changes."), widget<QLabel>("performanceStatus")->text());
    manual->setText(QStringLiteral("bad input"));
    EXPECT_TRUE(widget<QLabel>("performanceStatus")->text().contains(QStringLiteral("check the Manual")));
    press(QDialogButtonBox::Ok);
    EXPECT_TRUE(dialog->isVisible());
    EXPECT_EQ(QStringLiteral("bad input"), manual->text());
    EXPECT_EQ(1U, resources.writes.size());
    manual->setText(QStringLiteral("6"));
    exports.fail = false;
    press(QDialogButtonBox::Ok);
    EXPECT_EQ(QDialog::Accepted, dialog->result());
    EXPECT_EQ(1U, resources.writes.size());
}

TEST_F(PerformanceSettingsTest, SameLimitModeChangeAndAbsentStartupDoNotInventRestartOrStartupDefaults)
{
    resources.snapshot.startupEffectiveChoice.reset();
    resources.snapshot.startupSources.reset();
    resources.snapshot.cpuComputePermitsApplication.recommendedManualValue = 1;
    open();
    EXPECT_EQ(QStringLiteral("Unavailable"), widget<QLabel>("performanceCpuStartup")->text());
    mode(true, c::ResourceLimitMode::Manual);
    press(QDialogButtonBox::Ok);
    ASSERT_EQ(1U, resources.writes.size());
    EXPECT_TRUE(
        widget<QLabel>("performanceCpuApplication")->text().contains(QStringLiteral("Current limit: 1 (applied)")));
    EXPECT_FALSE(widget<QLabel>("performanceCpuApplication")->text().contains(QStringLiteral("Restart")));
    EXPECT_EQ(QStringLiteral("Unavailable"), widget<QLabel>("performanceCpuStartup")->text());
}

TEST_F(PerformanceSettingsTest, FallbackNamesIdentifyFieldsAndSourcesWithoutAddingProfileControls)
{
    resources.snapshot.warnings = {
        {c::ResourceSettingsField::CpuComputePermits, c::ResourceSettingsValueSource::Default, false},
        {c::ResourceSettingsField::ActiveRenders, c::ResourceSettingsValueSource::Saved, false},
        {c::ResourceSettingsField::Profile, c::ResourceSettingsValueSource::LaunchOverride, false},
        {c::ResourceSettingsField::Payload, c::ResourceSettingsValueSource::Default, false}};
    open();
    const auto warnings = widget<QLabel>("performanceWarnings")->text();
    EXPECT_TRUE(warnings.contains(QStringLiteral("CPU calculation limit: replacement from Default (not saved yet)")));
    EXPECT_TRUE(warnings.contains(QStringLiteral("Local Export limit: replacement from Saved (not saved yet)")));
    EXPECT_TRUE(
        warnings.contains(QStringLiteral("Performance profile: replacement from Launch override (not saved yet)")));
    EXPECT_TRUE(
        warnings.contains(QStringLiteral("Saved performance settings: replacement from Default (not saved yet)")));
    EXPECT_EQ(nullptr, dialog->findChild<QComboBox*>(QStringLiteral("performanceProfile")));
    EXPECT_TRUE(resources.writes.empty());
    press(QDialogButtonBox::Cancel);
    EXPECT_TRUE(resources.writes.empty());
}

TEST_F(PerformanceSettingsTest, FallbackNeedsExplicitOkAndReadOrVersionFailureNeverInventsDraft)
{
    resources.snapshot.warnings.push_back(
        {c::ResourceSettingsField::CpuComputePermits, c::ResourceSettingsValueSource::Default, false});
    open();
    EXPECT_TRUE(widget<QLabel>("performanceWarnings")
                    ->text()
                    .contains(QStringLiteral("CPU calculation limit: replacement from Default (not saved yet)")));
    press(QDialogButtonBox::Cancel);
    EXPECT_TRUE(resources.writes.empty());
    open();
    press(QDialogButtonBox::Ok);
    ASSERT_EQ(1U, resources.writes.size());
    EXPECT_TRUE(resources.snapshot.warnings.empty());
    for (auto code : {c::ResourceSettingsErrorCode::ReadFailed, c::ResourceSettingsErrorCode::UnsupportedVersion})
    {
        resources.readError = code;
        open();
        EXPECT_FALSE(widget<QComboBox>("performanceCpuMode")->isEnabled());
        press(QDialogButtonBox::Ok);
        EXPECT_TRUE(dialog->isVisible());
        EXPECT_EQ(1U, resources.writes.size());
        EXPECT_FALSE(widget<QLabel>("performanceStatus")->text().contains(QStringLiteral("private")));
        press(QDialogButtonBox::Cancel);
    }
}

}  // namespace
}  // namespace flexraw::ui::settings
