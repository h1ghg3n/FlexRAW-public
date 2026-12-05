#include <cstdint>
#include <limits>
#include <memory>

#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSettings>
#include <QTemporaryDir>

#include <gtest/gtest.h>

#include "runtime_resource_settings.h"

namespace flexraw::runtime
{
namespace
{

using namespace core::client;
constexpr auto SettingsKey = "runtime/resourceSettings/v1";
int rejectedWriteAttemptsRemaining = 0;

// 목적: isolated INI 저장소 ownership을 Runtime에 전달
// 입력: path: test-owned temporary 설정 파일
// 출력: 외부 application 설정을 참조하지 않는 저장 객체
[[nodiscard]] std::unique_ptr<QSettings> storage(const QString& path)
{
    return std::make_unique<QSettings>(path, QSettings::IniFormat);
}

// 목적: load 시 fallback/unknown version을 검증할 원시 payload 기록
// 입력: path/value: isolated 저장소와 JSON 또는 손상된 문자열
// 출력: 저장 완료를 확인한 설정 key
void writePayload(const QString& path, const QString& value)
{
    QSettings settings(path, QSettings::IniFormat);
    settings.setValue(QLatin1String(SettingsKey), value);
    settings.sync();
    ASSERT_EQ(QSettings::NoError, settings.status());
}

// 목적: QSettings 실제 atomic file 경로에서 성공하는 read backend 제공
// 입력: device/map: QSettings가 소유한 입력 device와 결과 map
// 출력: JSON object를 읽었으면 true
bool readTestFormat(QIODevice& device, QSettings::SettingsMap& map)
{
    const QJsonDocument document = QJsonDocument::fromJson(device.readAll());
    if (!document.isObject())
    {
        return false;
    }
    map = document.object().toVariantMap();
    return true;
}

// 목적: platform ACL 변경 없이 저장 callback 실패 주입
// 입력: device/map: 사용하지 않는 QSettings write context
// 출력: 항상 false
bool rejectTestWrite(QIODevice&, const QSettings::SettingsMap&)
{
    return false;
}

// 목적: 저장된 파일이 존재하는 상태의 backend read failure 주입
// 입력: device/map: 사용하지 않는 QSettings read context
// 출력: 항상 false
bool rejectTestRead(QIODevice&, QSettings::SettingsMap&)
{
    return false;
}

// 목적: 첫 write만 실패한 뒤 동일 backend에서 복구되는 실제 sync 경로 제공
// 입력: device/map: QSettings atomic output과 저장할 전체 map
// 출력: 지정 실패 횟수 이후 완전한 JSON을 썼으면 true
bool recoverableTestWrite(QIODevice& device, const QSettings::SettingsMap& map)
{
    if (rejectedWriteAttemptsRemaining > 0)
    {
        --rejectedWriteAttemptsRemaining;
        return false;
    }
    const QByteArray bytes = QJsonDocument(QJsonObject::fromVariantMap(map)).toJson();
    return device.write(bytes) == bytes.size();
}

TEST(RuntimeResourceSettingsTest, LoadsDefaultsWithoutPersistingOrClaimingAppliedCapacity)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const QString path = QDir(directory.path()).filePath(QStringLiteral("settings.ini"));
    RuntimeResourceSettings settings(storage(path));
    const auto result = settings.resourceSettings();
    ASSERT_TRUE(result.hasValue());
    const auto& snapshot = result.value();
    EXPECT_EQ(RuntimeResourceSettingsChoice{}, snapshot.savedChoice);
    EXPECT_FALSE(snapshot.storedFields.profile);
    ASSERT_TRUE(snapshot.startupSources.has_value());
    EXPECT_EQ(ResourceSettingsValueSource::Default, snapshot.startupSources->cpuComputePermits);
    EXPECT_EQ(ResourceSettingsApplicationState::ConfiguredOnly, snapshot.profileApplication.state);
    EXPECT_EQ(ResourceSettingsApplicationState::ConfiguredOnly, snapshot.cpuComputePermitsApplication.state);
    EXPECT_EQ(ResourceSettingsApplicationState::ConfiguredOnly, snapshot.activeRendersApplication.state);
    EXPECT_FALSE(snapshot.profileApplication.appliedValue.has_value());
    EXPECT_FALSE(snapshot.cpuComputePermitsApplication.appliedValue.has_value());
    EXPECT_FALSE(snapshot.activeRendersApplication.appliedValue.has_value());
    EXPECT_TRUE(snapshot.activeRendersApplication.scopes.empty());
    EXPECT_FALSE(QFile::exists(path));
}

TEST(RuntimeResourceSettingsTest, SavesIndependentChoicesAndKeepsStartupSnapshotUntilReopen)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const QString path = QDir(directory.path()).filePath(QStringLiteral("settings.ini"));
    RuntimeResourceSettingsChoice choice;
    choice.profile = RuntimePerformanceProfile::PreviewPriority;
    choice.cpuComputePermits = {ResourceLimitMode::Auto, std::numeric_limits<std::uint32_t>::max()};
    choice.activeRenders = {ResourceLimitMode::Manual, 3};
    {
        RuntimeResourceSettings settings(storage(path));
        ASSERT_TRUE(settings.resourceSettings().hasValue());
        const auto result = settings.saveResourceSettings(choice);
        ASSERT_TRUE(result.hasValue());
        EXPECT_EQ(choice, result.value().savedChoice);
        EXPECT_EQ(RuntimeResourceSettingsChoice{}, result.value().startupEffectiveChoice);
        EXPECT_EQ(choice, result.value().effectiveWithCurrentOverrides);
        EXPECT_EQ(ResourceSettingsValueSource::Saved, result.value().effectiveSources.profile);
        ASSERT_TRUE(result.value().startupSources.has_value());
        EXPECT_EQ(ResourceSettingsValueSource::Default, result.value().startupSources->profile);
        EXPECT_FALSE(result.value().cpuComputePermitsApplication.appliedValue.has_value());
    }
    RuntimeResourceSettings reopened(storage(path));
    const auto loaded = reopened.resourceSettings();
    ASSERT_TRUE(loaded.hasValue());
    EXPECT_EQ(choice, loaded.value().startupEffectiveChoice);
    EXPECT_EQ(choice, loaded.value().savedChoice);
    EXPECT_TRUE(loaded.value().warnings.empty());
}

TEST(RuntimeResourceSettingsTest, ResolvesPerFieldOverridesWithoutSavingThem)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const QString path = QDir(directory.path()).filePath(QStringLiteral("settings.ini"));
    RuntimeResourceSettingsChoice choice;
    choice.cpuComputePermits = {ResourceLimitMode::Manual, 8};
    choice.activeRenders = {ResourceLimitMode::Manual, 2};
    RuntimeResourceLaunchOverrides overrides;
    overrides.profile = RuntimePerformanceProfile::RenderPriority;
    overrides.cpuComputePermits = ResourceLimitChoice{ResourceLimitMode::Manual, 4};
    {
        RuntimeResourceSettings settings(storage(path), overrides);
        const auto result = settings.saveResourceSettings(choice);
        ASSERT_TRUE(result.hasValue());
        EXPECT_EQ(choice, result.value().savedChoice);
        EXPECT_EQ(4U, result.value().effectiveWithCurrentOverrides.cpuComputePermits.rememberedManualValue);
        EXPECT_EQ(2U, result.value().effectiveWithCurrentOverrides.activeRenders.rememberedManualValue);
        EXPECT_EQ(ResourceSettingsValueSource::LaunchOverride, result.value().effectiveSources.profile);
        EXPECT_EQ(ResourceSettingsValueSource::LaunchOverride, result.value().effectiveSources.cpuComputePermits);
        EXPECT_EQ(ResourceSettingsValueSource::Saved, result.value().effectiveSources.activeRenders);
        choice.cpuComputePermits.rememberedManualValue = 12;
        const auto changed = settings.saveResourceSettings(choice);
        ASSERT_TRUE(changed.hasValue());
        EXPECT_EQ(12U, changed.value().savedChoice.cpuComputePermits.rememberedManualValue);
        EXPECT_EQ(4U, changed.value().effectiveWithCurrentOverrides.cpuComputePermits.rememberedManualValue);
        EXPECT_EQ(result.value().startupEffectiveChoice, changed.value().startupEffectiveChoice);
    }
    RuntimeResourceSettings reopened(storage(path));
    const auto result = reopened.resourceSettings();
    ASSERT_TRUE(result.hasValue());
    EXPECT_EQ(choice, result.value().startupEffectiveChoice);
    EXPECT_EQ(RuntimePerformanceProfile::Balanced, result.value().savedChoice.profile);
}

TEST(RuntimeResourceSettingsTest, FallsBackOnlyInvalidStoredFieldsWithoutRepairingOnRead)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const QString path = QDir(directory.path()).filePath(QStringLiteral("settings.ini"));
    const QString payload = QStringLiteral(
        R"({"version":1,"profile":"responsive","cpuComputePermits":{"mode":"auto","manual":0},"activeRenders":{"mode":"manual","manual":5}})");
    writePayload(path, payload);
    RuntimeResourceSettings settings(storage(path));
    const auto result = settings.resourceSettings();
    ASSERT_TRUE(result.hasValue());
    EXPECT_EQ(RuntimePerformanceProfile::Responsive, result.value().savedChoice.profile);
    EXPECT_EQ(ResourceLimitChoice{}, result.value().savedChoice.cpuComputePermits);
    EXPECT_EQ(5U, result.value().savedChoice.activeRenders.rememberedManualValue);
    EXPECT_EQ(ResourceSettingsValueSource::Default, result.value().effectiveSources.cpuComputePermits);
    ASSERT_EQ(1U, result.value().warnings.size());
    EXPECT_EQ(ResourceSettingsField::CpuComputePermits, result.value().warnings[0].field);
    EXPECT_FALSE(result.value().warnings[0].repaired);
    QSettings observer(path, QSettings::IniFormat);
    EXPECT_EQ(payload, observer.value(QLatin1String(SettingsKey)).toString());
    ASSERT_TRUE(settings.saveResourceSettings(result.value().savedChoice).hasValue());
    EXPECT_TRUE(settings.resourceSettings().value().warnings.empty());
}

TEST(RuntimeResourceSettingsTest, RejectsInvalidChoicesAndOverridesWithoutWriting)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const QString path = QDir(directory.path()).filePath(QStringLiteral("settings.ini"));
    RuntimeResourceSettings settings(storage(path));
    RuntimeResourceSettingsChoice invalid;
    invalid.cpuComputePermits = {ResourceLimitMode::Auto, 0};
    const auto rejected = settings.saveResourceSettings(invalid);
    ASSERT_TRUE(rejected.hasError());
    EXPECT_EQ(ResourceSettingsErrorCode::InvalidArgument, rejected.error().code);
    EXPECT_FALSE(QFile::exists(path));
    RuntimeResourceLaunchOverrides overrides;
    overrides.activeRenders = ResourceLimitChoice{ResourceLimitMode::Manual, std::nullopt};
    RuntimeResourceSettings invalidOverride(storage(path), overrides);
    const auto loaded = invalidOverride.resourceSettings();
    ASSERT_TRUE(loaded.hasError());
    EXPECT_EQ(ResourceSettingsErrorCode::InvalidArgument, loaded.error().code);
    EXPECT_FALSE(QFile::exists(path));
}

TEST(RuntimeResourceSettingsTest, DistinguishesMalformedPayloadFromUnknownVersionAndPreservesOtherKeys)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const QString path = QDir(directory.path()).filePath(QStringLiteral("settings.ini"));
    writePayload(path, QStringLiteral("not-json"));
    RuntimeResourceSettings malformed(storage(path));
    const auto fallback = malformed.resourceSettings();
    ASSERT_TRUE(fallback.hasValue());
    ASSERT_EQ(1U, fallback.value().warnings.size());
    EXPECT_EQ(ResourceSettingsField::Payload, fallback.value().warnings[0].field);
    const QString future = QStringLiteral(R"({"version":2})");
    writePayload(path, future);
    RuntimeResourceSettings unknown(storage(path));
    const auto rejected = unknown.saveResourceSettings({});
    ASSERT_TRUE(rejected.hasError());
    EXPECT_EQ(ResourceSettingsErrorCode::UnsupportedVersion, rejected.error().code);
    QSettings observer(path, QSettings::IniFormat);
    EXPECT_EQ(future, observer.value(QLatin1String(SettingsKey)).toString());
    observer.remove(QLatin1String(SettingsKey));
    observer.setValue(QStringLiteral("existing/unrelated"), 17);
    observer.sync();
    RuntimeResourceSettings clean(storage(path));
    ASSERT_TRUE(clean.saveResourceSettings({}).hasValue());
    observer.sync();
    EXPECT_EQ(17, observer.value(QStringLiteral("existing/unrelated")).toInt());
}

TEST(RuntimeResourceSettingsTest, ReportsWriteFailureAndRestoresTheUnwrittenKey)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const QString blocker = QDir(directory.path()).filePath(QStringLiteral("blocked"));
    QFile file(blocker);
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
    file.close();
    auto ownedStorage = storage(QDir(blocker).filePath(QStringLiteral("settings.ini")));
    QSettings* const observer = ownedStorage.get();
    RuntimeResourceSettings settings(std::move(ownedStorage));
    ASSERT_TRUE(settings.resourceSettings().hasValue());
    const auto failed = settings.saveResourceSettings({});
    ASSERT_TRUE(failed.hasError());
    EXPECT_EQ(ResourceSettingsErrorCode::WriteFailed, failed.error().code);
    EXPECT_FALSE(observer->contains(QLatin1String(SettingsKey)));
    EXPECT_TRUE(QFile::exists(blocker));
}

TEST(RuntimeResourceSettingsTest, CapturesStartupBeforeTheFirstAdapterRead)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const QString path = QDir(directory.path()).filePath(QStringLiteral("settings.ini"));
    RuntimeResourceSettings settings(storage(path));
    writePayload(
        path,
        QStringLiteral(
            R"({"version":1,"profile":"responsive","cpuComputePermits":{"mode":"auto"},"activeRenders":{"mode":"manual","manual":2}})"));
    const auto result = settings.resourceSettings();
    ASSERT_TRUE(result.hasValue());
    EXPECT_EQ(RuntimeResourceSettingsChoice{}, result.value().startupEffectiveChoice);
    EXPECT_EQ(RuntimeResourceSettingsChoice{}, result.value().savedChoice);
}

TEST(RuntimeResourceSettingsTest, AtomicWriteFailurePreservesExistingPayloadAndLastCommittedSnapshot)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const QString path = QDir(directory.path()).filePath(QStringLiteral("settings.r1writefail"));
    const QString payload = QStringLiteral(
        R"({"version":1,"profile":"balanced","cpuComputePermits":{"mode":"manual","manual":8},"activeRenders":{"mode":"manual","manual":2}})");
    const QByteArray original = QJsonDocument(QJsonObject{{QLatin1String(SettingsKey), payload}}).toJson();
    QFile file(path);
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
    ASSERT_EQ(original.size(), file.write(original));
    file.close();
    const auto format = QSettings::registerFormat(QStringLiteral("r1writefail"), readTestFormat, rejectTestWrite);
    ASSERT_NE(QSettings::InvalidFormat, format);
    RuntimeResourceSettings settings(std::make_unique<QSettings>(path, format));
    const auto before = settings.resourceSettings();
    ASSERT_TRUE(before.hasValue());
    auto changed = before.value().savedChoice;
    changed.cpuComputePermits.rememberedManualValue = 16;
    const auto failed = settings.saveResourceSettings(changed);
    ASSERT_TRUE(failed.hasError());
    EXPECT_EQ(ResourceSettingsErrorCode::WriteFailed, failed.error().code);
    ASSERT_TRUE(file.open(QIODevice::ReadOnly));
    EXPECT_EQ(original, file.readAll());
    file.close();
    const auto retried = settings.resourceSettings();
    ASSERT_TRUE(retried.hasValue());
    EXPECT_EQ(before.value().savedChoice, retried.value().savedChoice);
    EXPECT_EQ(before.value().startupEffectiveChoice, retried.value().startupEffectiveChoice);
}

TEST(RuntimeResourceSettingsTest, ReportsBackendReadFailureWithoutInventingStartupValues)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const QString path = QDir(directory.path()).filePath(QStringLiteral("settings.r1readfail"));
    QFile file(path);
    ASSERT_TRUE(file.open(QIODevice::WriteOnly));
    ASSERT_EQ(2, file.write("{}"));
    file.close();
    const auto format = QSettings::registerFormat(QStringLiteral("r1readfail"), rejectTestRead, rejectTestWrite);
    ASSERT_NE(QSettings::InvalidFormat, format);
    RuntimeResourceSettings settings(std::make_unique<QSettings>(path, format));
    const auto failed = settings.resourceSettings();
    ASSERT_TRUE(failed.hasError());
    EXPECT_EQ(ResourceSettingsErrorCode::ReadFailed, failed.error().code);
}

TEST(RuntimeResourceSettingsTest, ExplicitSaveRetryCanCommitAfterBackendRecovery)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const QString path = QDir(directory.path()).filePath(QStringLiteral("settings.r1recoverable"));
    const auto format =
        QSettings::registerFormat(QStringLiteral("r1recoverable"), readTestFormat, recoverableTestWrite);
    ASSERT_NE(QSettings::InvalidFormat, format);
    RuntimeResourceSettings settings(std::make_unique<QSettings>(path, format));
    RuntimeResourceSettingsChoice choice;
    choice.activeRenders = {ResourceLimitMode::Manual, 5};
    rejectedWriteAttemptsRemaining = 1;
    const auto failed = settings.saveResourceSettings(choice);
    ASSERT_TRUE(failed.hasError());
    EXPECT_EQ(ResourceSettingsErrorCode::WriteFailed, failed.error().code);
    const auto retried = settings.saveResourceSettings(choice);
    ASSERT_TRUE(retried.hasValue());
    EXPECT_EQ(choice, retried.value().savedChoice);
    EXPECT_EQ(RuntimeResourceSettingsChoice{}, retried.value().startupEffectiveChoice);
    RuntimeResourceSettings reopened(std::make_unique<QSettings>(path, format));
    const auto loaded = reopened.resourceSettings();
    ASSERT_TRUE(loaded.hasValue());
    EXPECT_EQ(choice, loaded.value().startupEffectiveChoice);
}

}  // namespace
}  // namespace flexraw::runtime
