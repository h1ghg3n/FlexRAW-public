#include "runtime_resource_settings.h"

#include <array>
#include <cmath>
#include <stdexcept>
#include <utility>

#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QSettings>
#include <QVariant>

namespace flexraw::runtime
{
namespace
{

using namespace core::client;

constexpr auto SettingsKey = "runtime/resourceSettings/v1";
constexpr std::array<const char*, 4> ProfileNames{"responsive", "balanced", "render-priority", "preview-priority"};

// 목적: 사용자에게 직접 표시하지 않는 typed 설정 오류 생성
// 입력: code/message: 실패 분류와 진단 문자열
// 출력: 실패 result
[[nodiscard]] RuntimeResourceSettingsResult failure(const ResourceSettingsErrorCode code, const char* message)
{
    return RuntimeResourceSettingsResult::failure({code, message});
}

// 목적: 저장 객체에서 유효한 profile 이름을 해석
// 입력: value: JSON profile 필드
// 출력: 현재 enum 또는 빈 값
[[nodiscard]] std::optional<RuntimePerformanceProfile> parseProfile(const QJsonValue& value)
{
    if (!value.isString())
    {
        return std::nullopt;
    }
    for (std::size_t index = 0; index < ProfileNames.size(); ++index)
    {
        if (value.toString() == QLatin1String(ProfileNames[index]))
        {
            return static_cast<RuntimePerformanceProfile>(index);
        }
    }
    return std::nullopt;
}

// 목적: count mode와 remembered manual을 coercion 없이 해석
// 입력: value: JSON count choice
// 출력: Auto에서도 수동 값이 유효한 choice 또는 빈 값
[[nodiscard]] std::optional<ResourceLimitChoice> parseLimit(const QJsonValue& value)
{
    if (!value.isObject())
    {
        return std::nullopt;
    }
    const QJsonObject object = value.toObject();
    const QJsonValue mode = object.value(QStringLiteral("mode"));
    if (!mode.isString() || (mode.toString() != QLatin1String("auto") && mode.toString() != QLatin1String("manual")))
    {
        return std::nullopt;
    }
    ResourceLimitChoice choice;
    choice.mode = mode.toString() == QLatin1String("manual") ? ResourceLimitMode::Manual : ResourceLimitMode::Auto;
    const QJsonValue manual = object.value(QStringLiteral("manual"));
    if (!manual.isNull() && !manual.isUndefined())
    {
        const double number = manual.toDouble();
        if (!manual.isDouble() || !std::isfinite(number) || number < ResourceManualValueMinimum ||
            number > ResourceManualValueMaximum || std::floor(number) != number)
        {
            return std::nullopt;
        }
        choice.rememberedManualValue = static_cast<std::uint32_t>(number);
    }
    return isValidResourceLimitChoice(choice) ? std::optional{choice} : std::nullopt;
}

// 목적: 잘못된 저장 필드의 일시적 default fallback 기록
// 입력: snapshot/field: 경고를 추가할 snapshot과 필드
// 출력: 저장소를 수정하지 않는 warning 추가
void warn(RuntimeResourceSettingsSnapshot& snapshot, const ResourceSettingsField field)
{
    snapshot.warnings.push_back({field, ResourceSettingsValueSource::Default, false});
}

// 목적: known version object의 각 설정을 독립 검증
// 입력: object: version 검증을 마친 저장 JSON
// 출력: 유효한 저장 필드와 invalid-field warning을 가진 snapshot
[[nodiscard]] RuntimeResourceSettingsSnapshot parseChoice(const QJsonObject& object)
{
    RuntimeResourceSettingsSnapshot snapshot;
    const auto profile = parseProfile(object.value(QStringLiteral("profile")));
    if (profile.has_value())
    {
        snapshot.savedChoice.profile = *profile;
        snapshot.storedFields.profile = true;
    }
    else
    {
        warn(snapshot, ResourceSettingsField::Profile);
    }
    const auto cpu = parseLimit(object.value(QStringLiteral("cpuComputePermits")));
    if (cpu.has_value())
    {
        snapshot.savedChoice.cpuComputePermits = *cpu;
        snapshot.storedFields.cpuComputePermits = true;
    }
    else
    {
        warn(snapshot, ResourceSettingsField::CpuComputePermits);
    }
    const auto renders = parseLimit(object.value(QStringLiteral("activeRenders")));
    if (renders.has_value())
    {
        snapshot.savedChoice.activeRenders = *renders;
        snapshot.storedFields.activeRenders = true;
    }
    else
    {
        warn(snapshot, ResourceSettingsField::ActiveRenders);
    }
    return snapshot;
}

// 목적: saved/default보다 우선하는 현재 process override를 순수 값으로 resolve
// 입력: snapshot: 저장 필드 snapshot, overrides: 검증된 launch override
// 출력: 실제 적용을 주장하지 않는 effective choice/source 갱신
void resolveChoice(RuntimeResourceSettingsSnapshot& snapshot, const RuntimeResourceLaunchOverrides& overrides)
{
    snapshot.effectiveWithCurrentOverrides = snapshot.savedChoice;
    snapshot.effectiveSources = {snapshot.storedFields.profile ? ResourceSettingsValueSource::Saved
                                                               : ResourceSettingsValueSource::Default,
                                 snapshot.storedFields.cpuComputePermits ? ResourceSettingsValueSource::Saved
                                                                         : ResourceSettingsValueSource::Default,
                                 snapshot.storedFields.activeRenders ? ResourceSettingsValueSource::Saved
                                                                     : ResourceSettingsValueSource::Default};
    if (overrides.profile.has_value())
    {
        snapshot.effectiveWithCurrentOverrides.profile = *overrides.profile;
        snapshot.effectiveSources.profile = ResourceSettingsValueSource::LaunchOverride;
    }
    if (overrides.cpuComputePermits.has_value())
    {
        snapshot.effectiveWithCurrentOverrides.cpuComputePermits = *overrides.cpuComputePermits;
        snapshot.effectiveSources.cpuComputePermits = ResourceSettingsValueSource::LaunchOverride;
    }
    if (overrides.activeRenders.has_value())
    {
        snapshot.effectiveWithCurrentOverrides.activeRenders = *overrides.activeRenders;
        snapshot.effectiveSources.activeRenders = ResourceSettingsValueSource::LaunchOverride;
    }
}

// 목적: count choice를 하나의 JSON 필드로 encode
// 입력: choice: 검증된 mode와 optional remembered value
// 출력: coercion 없이 round-trip 가능한 object
[[nodiscard]] QJsonObject encodeLimit(const ResourceLimitChoice& choice)
{
    return {{QStringLiteral("mode"), choice.mode == ResourceLimitMode::Auto ? "auto" : "manual"},
            {QStringLiteral("manual"),
             choice.rememberedManualValue.has_value() ? QJsonValue(static_cast<double>(*choice.rememberedManualValue))
                                                      : QJsonValue(QJsonValue::Null)}};
}

// 목적: 전체 editable choice를 atomic write 단위의 versioned payload로 encode
// 입력: choice: 검증된 사용자 선택
// 출력: 하나의 QSettings key에 저장할 JSON 문자열
[[nodiscard]] QString encodeChoice(const RuntimeResourceSettingsChoice& choice)
{
    const QJsonObject object{{QStringLiteral("version"), 1},
                             {QStringLiteral("profile"), ProfileNames[static_cast<std::size_t>(choice.profile)]},
                             {QStringLiteral("cpuComputePermits"), encodeLimit(choice.cpuComputePermits)},
                             {QStringLiteral("activeRenders"), encodeLimit(choice.activeRenders)}};
    return QString::fromUtf8(QJsonDocument(object).toJson(QJsonDocument::Compact));
}

}  // namespace

RuntimeResourceSettings::RuntimeResourceSettings(std::unique_ptr<QSettings> settings,
                                                 RuntimeResourceLaunchOverrides overrides)
    : m_settings(std::move(settings)), m_overrides(std::move(overrides))
{
    if (m_settings == nullptr)
    {
        throw std::invalid_argument("Runtime resource settings storage must not be null.");
    }
    if (m_settings->parent() != nullptr || !m_settings->group().isEmpty())
    {
        throw std::invalid_argument("Runtime resource settings require unparented root storage ownership.");
    }
    m_settings->setFallbacksEnabled(false);
    m_settings->setAtomicSyncRequired(true);
    m_snapshot = resourceSettings();
}

RuntimeResourceSettings::~RuntimeResourceSettings() = default;

void RuntimeResourceSettings::reopenStorageAfterError()
{
    const QString fileName = m_settings->fileName();
    const QSettings::Format format = m_settings->format();
    m_settings.reset();
    m_settings = std::make_unique<QSettings>(fileName, format);
    m_settings->setFallbacksEnabled(false);
    m_settings->setAtomicSyncRequired(true);
}

RuntimeResourceSettingsResult RuntimeResourceSettings::resourceSettings()
{
    if (m_snapshot.has_value())
    {
        return *m_snapshot;
    }
    if ((m_overrides.profile.has_value() && !isValidRuntimePerformanceProfile(*m_overrides.profile)) ||
        (m_overrides.cpuComputePermits.has_value() && !isValidResourceLimitChoice(*m_overrides.cpuComputePermits)) ||
        (m_overrides.activeRenders.has_value() && !isValidResourceLimitChoice(*m_overrides.activeRenders)))
    {
        return failure(ResourceSettingsErrorCode::InvalidArgument, "Invalid resource settings launch override.");
    }
    m_settings->sync();
    if (m_settings->status() != QSettings::NoError)
    {
        return failure(ResourceSettingsErrorCode::ReadFailed, "Unable to read Runtime resource settings.");
    }
    RuntimeResourceSettingsSnapshot snapshot;
    if (m_settings->contains(QLatin1String(SettingsKey)))
    {
        QJsonParseError parseError;
        const QJsonDocument document =
            QJsonDocument::fromJson(m_settings->value(QLatin1String(SettingsKey)).toString().toUtf8(), &parseError);
        if (parseError.error != QJsonParseError::NoError || !document.isObject())
        {
            warn(snapshot, ResourceSettingsField::Payload);
        }
        else
        {
            const QJsonObject object = document.object();
            const QJsonValue version = object.value(QStringLiteral("version"));
            if (!version.isDouble() || version.toDouble() != 1.0)
            {
                return failure(ResourceSettingsErrorCode::UnsupportedVersion, "Unsupported resource settings version.");
            }
            snapshot = parseChoice(object);
        }
    }
    resolveChoice(snapshot, m_overrides);
    snapshot.startupEffectiveChoice = snapshot.effectiveWithCurrentOverrides;
    snapshot.startupSources = snapshot.effectiveSources;
    return RuntimeResourceSettingsResult::success(std::move(snapshot));
}

RuntimeResourceSettingsResult RuntimeResourceSettings::saveResourceSettings(const RuntimeResourceSettingsChoice& choice)
{
    if (!isValidRuntimeResourceSettingsChoice(choice))
    {
        return failure(ResourceSettingsErrorCode::InvalidArgument, "Invalid Runtime resource settings choice.");
    }
    const auto previous = resourceSettings();
    if (previous.hasError())
    {
        return previous;
    }
    if (m_settings->status() != QSettings::NoError)
    {
        reopenStorageAfterError();
    }
    const bool existed = m_settings->contains(QLatin1String(SettingsKey));
    const QVariant oldValue = m_settings->value(QLatin1String(SettingsKey));
    m_settings->setValue(QLatin1String(SettingsKey), encodeChoice(choice));
    m_settings->sync();
    if (m_settings->status() != QSettings::NoError)
    {
        if (existed)
        {
            m_settings->setValue(QLatin1String(SettingsKey), oldValue);
        }
        else
        {
            m_settings->remove(QLatin1String(SettingsKey));
        }
        return failure(ResourceSettingsErrorCode::WriteFailed, "Unable to save Runtime resource settings.");
    }
    RuntimeResourceSettingsSnapshot updated = previous.value();
    updated.savedChoice = choice;
    updated.storedFields = {true, true, true};
    updated.warnings.clear();
    resolveChoice(updated, m_overrides);
    m_snapshot = RuntimeResourceSettingsResult::success(std::move(updated));
    return *m_snapshot;
}

}  // namespace flexraw::runtime
