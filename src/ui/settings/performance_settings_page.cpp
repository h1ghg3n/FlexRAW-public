#include "performance_settings_page.h"

#include <charconv>

#include <QByteArray>
#include <QComboBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QLabel>
#include <QLineEdit>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QStringList>
#include <QVBoxLayout>

#include "settings_page_header.h"

namespace flexraw::ui::settings
{
namespace c = core::client;
namespace
{

// 목적: integer overflow나 widget clamp 없이 양의 uint32 text 검사
// 입력: text: 사용자 입력
// 출력: 완전한 양의 uint32 또는 빈 값
std::optional<std::uint32_t> parseCount(const QString& text)
{
    const auto bytes = text.trimmed().toLatin1();
    std::uint32_t value = 0;
    const auto parsed = std::from_chars(bytes.constData(), bytes.constData() + bytes.size(), value);
    return parsed.ec == std::errc{} && parsed.ptr == bytes.constData() + bytes.size() && value > 0
               ? std::optional{value}
               : std::nullopt;
}

// 목적: 실제 consumer가 제공한 inclusive 범위의 유효성 확인
// 입력: range: optional 실행 범위
// 출력: 지원 범위가 제공됐으면 true
bool hasRange(const std::optional<c::ResourceManualRange>& range)
{
    return range && range->minimum > 0 && range->maximum >= range->minimum;
}

// 목적: Runtime count가 해당 실행 범위 안인지 확인
// 입력: value: positive count, range: inclusive 실행 범위
// 출력: 범위 안이면 true
bool inRange(std::uint32_t value, const std::optional<c::ResourceManualRange>& range)
{
    return hasRange(range) && value >= range->minimum && value <= range->maximum;
}

// 목적: 대체된 저장 항목을 localized 제품 이름으로 표시
// 입력: field: Runtime fallback 항목
// 출력: control을 추가하지 않는 사용자 표시 이름
QString fallbackFieldText(c::ResourceSettingsField field)
{
    switch (field)
    {
    case c::ResourceSettingsField::CpuComputePermits:
        return PerformanceSettingsPage::tr("CPU calculation limit");
    case c::ResourceSettingsField::ActiveRenders:
        return PerformanceSettingsPage::tr("Local Export limit");
    case c::ResourceSettingsField::Profile:
        return PerformanceSettingsPage::tr("Performance profile");
    case c::ResourceSettingsField::Payload:
        return PerformanceSettingsPage::tr("Saved performance settings");
    }
    return PerformanceSettingsPage::tr("Saved performance settings");
}

}  // namespace

PerformanceSettingsPage::PerformanceSettingsPage(c::IRuntimeResourceSettingsClient& client, QWidget* parent)
    : QWidget(parent), m_client(&client)
{
    setObjectName(QStringLiteral("performanceSettingsPage"));
    auto* layout = new QVBoxLayout(this);
    layout->addWidget(new SettingsPageHeader(
        tr("Performance"),
        tr("Choose saved limits. Saving does not change the limits of this running application."),
        this));
    auto* scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    auto* content = new QWidget(scroll);
    auto* body = new QVBoxLayout(content);
    m_cpu = createCountControls(true);
    m_local = createCountControls(false);
    body->addWidget(m_cpu.group);
    body->addWidget(m_local.group);
    auto* assumption = new QLabel(tr("The values below assume the same startup overrides are reused; "
                                     "they do not predict the next launch."),
                                  content);
    assumption->setWordWrap(true);
    body->addWidget(assumption);
    m_warnings = new QLabel(content);
    m_warnings->setObjectName(QStringLiteral("performanceWarnings"));
    m_warnings->setWordWrap(true);
    body->addWidget(m_warnings);
    body->addStretch();
    scroll->setWidget(content);
    layout->addWidget(scroll);
    auto* restartNotice = new QLabel(tr("Changes take effect the next time Flexraw starts."), this);
    restartNotice->setObjectName(QStringLiteral("performanceRestartNotice"));
    restartNotice->setWordWrap(true);
    layout->addWidget(restartNotice);
    m_status = new QLabel(this);
    m_status->setObjectName(QStringLiteral("performanceStatus"));
    m_status->setWordWrap(true);
    layout->addWidget(m_status);
    const auto loaded = m_client->resourceSettings();
    if (loaded.hasError())
    {
        m_cpu.mode->setEnabled(false);
        m_cpu.manual->setEnabled(false);
        m_local.mode->setEnabled(false);
        m_local.manual->setEnabled(false);
        showError(loaded.error());
        return;
    }
    m_snapshot = loaded.value();
    m_draft = m_snapshot->savedChoice;
    presentSnapshot();
}

PerformanceSettingsPage::CountControls PerformanceSettingsPage::createCountControls(bool cpu)
{
    CountControls controls;
    const QString prefix = cpu ? QStringLiteral("performanceCpu") : QStringLiteral("performanceLocal");
    controls.group = new QGroupBox(cpu ? tr("CPU calculation limit") : tr("Concurrent Local Export limit"), this);
    auto* layout = new QFormLayout(controls.group);
    auto* description = new QLabel(
        cpu ? tr("Applies to geometry and Develop calculations in the areas listed below. Decode, encode, analysis "
                 "and additional threads used by external libraries are excluded. This does not limit all CPU work in "
                 "Flexraw. Small limits can delay previews during Local Export. Auto uses available logical threads "
                 "minus 1 below 8 threads, or minus 2 from 8 threads, with a minimum limit of 1.")
            : tr("All Local Export items share this limit. Actual parallel work may be lower because of individual "
                 "export limits and available CPU/RAM "
                 "resources. Auto uses logical threads minus 4, between 1 and 24 images. Available and resident memory "
                 "can reduce the number actually running. Remote Export and Worker limits are separate."),
        controls.group);
    description->setObjectName(prefix + QStringLiteral("Description"));
    description->setWordWrap(true);
    layout->addRow(description);
    controls.mode = new QComboBox(controls.group);
    controls.mode->setObjectName(prefix + QStringLiteral("Mode"));
    controls.mode->setAccessibleName(cpu ? tr("CPU limit mode") : tr("Local Export limit mode"));
    controls.mode->addItem(tr("Auto"), static_cast<int>(c::ResourceLimitMode::Auto));
    controls.mode->addItem(tr("Manual"), static_cast<int>(c::ResourceLimitMode::Manual));
    layout->addRow(tr("Saved mode"), controls.mode);
    controls.manual = new QLineEdit(controls.group);
    controls.manual->setObjectName(prefix + QStringLiteral("Manual"));
    controls.manual->setAccessibleName(cpu ? tr("CPU manual upper limit") : tr("Local Export manual upper limit"));
    controls.manual->setToolTip(
        tr("The Manual value is kept while using the default, but is only used when Manual is selected."));
    controls.manual->setPlaceholderText(tr("Enter a positive integer"));
    controls.manual->setInputMethodHints(Qt::ImhDigitsOnly);
    layout->addRow(tr("Manual upper limit"), controls.manual);
    const auto row = [&](const char* suffix, const QString& title) {
        auto* label = new QLabel(tr("Unavailable"), controls.group);
        label->setObjectName(prefix + QString::fromLatin1(suffix));
        label->setWordWrap(true);
        label->setTextInteractionFlags(Qt::TextSelectableByMouse);
        layout->addRow(title, label);
        return label;
    };
    controls.range = row("Range", tr("Supported manual range"));
    controls.recommendation = row("Recommendation", tr("Recommended manual limit"));
    controls.saved = row("Saved", tr("Saved settings"));
    controls.startup = row("Startup", tr("When Flexraw started"));
    controls.effective = row("Effective", tr("Using current startup overrides"));
    controls.application = row("Application", tr("This run"));
    controls.scopes = row("Scopes", tr("Applies to"));
    connect(controls.mode, &QComboBox::currentIndexChanged, this, [this, cpu] { changeMode(cpu); });
    connect(controls.manual, &QLineEdit::textChanged, this, [this, cpu] { editManual(cpu); });
    return controls;
}

void PerformanceSettingsPage::changeMode(bool cpu)
{
    if (!m_draft || !m_snapshot)
        return;
    auto& controls = cpu ? m_cpu : m_local;
    auto& choice = cpu ? m_draft->cpuComputePermits : m_draft->activeRenders;
    const auto& application = cpu ? m_snapshot->cpuComputePermitsApplication : m_snapshot->activeRendersApplication;
    choice.mode = static_cast<c::ResourceLimitMode>(controls.mode->currentData().toInt());
    if (choice.mode == c::ResourceLimitMode::Manual && !controls.manualInitialized)
    {
        controls.manualInitialized = true;
        if (!choice.rememberedManualValue && application.recommendedManualValue &&
            inRange(*application.recommendedManualValue, application.manualRange))
        {
            choice.rememberedManualValue = application.recommendedManualValue;
            controls.manual->setText(QString::number(*choice.rememberedManualValue));
        }
    }
    controls.manual->setEnabled(choice.mode == c::ResourceLimitMode::Manual && hasRange(application.manualRange));
    refreshDraftStatus();
}

void PerformanceSettingsPage::editManual(bool cpu)
{
    if (!m_draft)
        return;
    auto& choice = cpu ? m_draft->cpuComputePermits : m_draft->activeRenders;
    const auto value = parseCount((cpu ? m_cpu : m_local).manual->text());
    if (value)
        choice.rememberedManualValue = value;
    refreshDraftStatus();
}

QString PerformanceSettingsPage::choiceText(const c::ResourceLimitChoice& choice) const
{
    if (choice.mode == c::ResourceLimitMode::Manual)
        return choice.rememberedManualValue ? tr("Manual: %1").arg(*choice.rememberedManualValue)
                                            : tr("Manual: no value");
    return choice.rememberedManualValue ? tr("Auto; stored Manual limit: %1").arg(*choice.rememberedManualValue)
                                        : tr("Auto; no stored Manual limit");
}

QString PerformanceSettingsPage::sourceText(c::ResourceSettingsValueSource source) const
{
    switch (source)
    {
    case c::ResourceSettingsValueSource::Default:
        return tr("Default");
    case c::ResourceSettingsValueSource::Saved:
        return tr("Saved");
    case c::ResourceSettingsValueSource::LaunchOverride:
        return tr("Launch override");
    }
    return tr("Unavailable");
}

void PerformanceSettingsPage::presentCount(bool cpu)
{
    auto& controls = cpu ? m_cpu : m_local;
    const auto& snapshot = *m_snapshot;
    const auto& choice = cpu ? m_draft->cpuComputePermits : m_draft->activeRenders;
    const auto& saved = cpu ? snapshot.savedChoice.cpuComputePermits : snapshot.savedChoice.activeRenders;
    const auto& app = cpu ? snapshot.cpuComputePermitsApplication : snapshot.activeRendersApplication;
    const QSignalBlocker modeBlock(controls.mode), manualBlock(controls.manual);
    controls.mode->setCurrentIndex(controls.mode->findData(static_cast<int>(choice.mode)));
    controls.manual->setText(choice.rememberedManualValue ? QString::number(*choice.rememberedManualValue) : QString{});
    controls.manualInitialized = controls.manualInitialized || choice.mode == c::ResourceLimitMode::Manual ||
                                 choice.rememberedManualValue.has_value();
    controls.mode->setEnabled(hasRange(app.manualRange));
    controls.manual->setEnabled(hasRange(app.manualRange) && choice.mode == c::ResourceLimitMode::Manual);
    controls.range->setText(hasRange(app.manualRange)
                                ? tr("%1 to %2 (inclusive)").arg(app.manualRange->minimum).arg(app.manualRange->maximum)
                                : tr("Currently unavailable for editing."));
    controls.recommendation->setText(app.recommendedManualValue && inRange(*app.recommendedManualValue, app.manualRange)
                                         ? tr("%1 (suggested when selecting Manual)").arg(*app.recommendedManualValue)
                                         : tr("Unavailable"));
    const bool stored = cpu ? snapshot.storedFields.cpuComputePermits : snapshot.storedFields.activeRenders;
    controls.saved->setText(tr("%1 (%2)").arg(
        choiceText(saved),
        sourceText(stored ? c::ResourceSettingsValueSource::Saved : c::ResourceSettingsValueSource::Default)));
    if (snapshot.startupEffectiveChoice)
    {
        const auto& startup =
            cpu ? snapshot.startupEffectiveChoice->cpuComputePermits : snapshot.startupEffectiveChoice->activeRenders;
        const auto source = snapshot.startupSources ? sourceText(cpu ? snapshot.startupSources->cpuComputePermits
                                                                     : snapshot.startupSources->activeRenders)
                                                    : tr("source unavailable");
        controls.startup->setText(tr("%1 (%2)").arg(choiceText(startup), source));
    }
    else
        controls.startup->setText(tr("Unavailable"));
    controls.effective->setText(tr("%1 (%2)").arg(
        choiceText(cpu ? snapshot.effectiveWithCurrentOverrides.cpuComputePermits
                       : snapshot.effectiveWithCurrentOverrides.activeRenders),
        sourceText(cpu ? snapshot.effectiveSources.cpuComputePermits : snapshot.effectiveSources.activeRenders)));
    QStringList scopes;
    bool preview = false, local = false;
    for (const auto scope : app.scopes)
    {
        if (scope == c::ResourceSettingsScope::DesktopPreview)
        {
            scopes << tr("Desktop Preview");
            preview = true;
        }
        else if (scope == c::ResourceSettingsScope::LocalExport)
        {
            scopes << tr("Local Export");
            local = true;
        }
        else if (scope == c::ResourceSettingsScope::Worker)
            scopes << tr("Worker");
    }
    if (cpu)
        controls.group->setTitle(preview && local ? tr("Preview / Local Export shared CPU limit")
                                                  : tr("CPU calculation limit"));
    controls.scopes->setText(scopes.isEmpty() ? tr("Currently unavailable") : scopes.join(QStringLiteral(", ")));
    if (app.state == c::ResourceSettingsApplicationState::ConfiguredOnly)
        controls.application->setText(tr("Configured only; currently unavailable."));
    else if (!app.appliedValue || scopes.isEmpty())
        controls.application->setText(tr("Unavailable"));
    else
        controls.application->setText(
            app.state == c::ResourceSettingsApplicationState::PendingRestart
                ? tr("Current limit: %1. Restart required for the saved setting.").arg(*app.appliedValue)
                : tr("Current limit: %1 (applied)").arg(*app.appliedValue));
}

void PerformanceSettingsPage::presentSnapshot()
{
    presentCount(true);
    presentCount(false);
    QStringList warnings;
    for (const auto& warning : m_snapshot->warnings)
        warnings << tr("%1: replacement from %2 (%3).")
                        .arg(fallbackFieldText(warning.field),
                             sourceText(warning.fallbackSource),
                             warning.repaired ? tr("saved") : tr("not saved yet"));
    if (!warnings.isEmpty())
        warnings << tr("Opening this page does not repair saved settings. Press OK to save their replacement values.");
    m_warnings->setText(warnings.join(QLatin1Char('\n')));
    refreshDraftStatus();
}

bool PerformanceSettingsPage::isManualInputValid(bool cpu) const
{
    const auto& controls = cpu ? m_cpu : m_local;
    const auto& choice = cpu ? m_draft->cpuComputePermits : m_draft->activeRenders;
    const auto& application = cpu ? m_snapshot->cpuComputePermitsApplication : m_snapshot->activeRendersApplication;
    if (!hasRange(application.manualRange) || choice.mode == c::ResourceLimitMode::Auto)
        return true;
    const auto value = parseCount(controls.manual->text());
    return value && inRange(*value, application.manualRange);
}

void PerformanceSettingsPage::refreshDraftStatus()
{
    if (!m_snapshot || !m_draft)
        return;
    if (!isManualInputValid(true) || !isManualInputValid(false))
        m_status->setText(tr("Unsaved changes: check the Manual limits and supported ranges."));
    else if (*m_draft != m_snapshot->savedChoice)
        m_status->setText(tr("Unsaved performance settings."));
    else if (!m_snapshot->warnings.empty())
        m_status->setText(tr("Press OK to explicitly save the replacement performance settings."));
    else
        m_status->setText(tr("No unsaved performance changes."));
}

bool PerformanceSettingsPage::validateCount(bool cpu)
{
    if (isManualInputValid(cpu))
        return true;
    m_status->setText(cpu ? tr("Enter a valid CPU Manual value within the supported range.")
                          : tr("Enter a valid Local Export Manual value within the supported range."));
    (cpu ? m_cpu : m_local).manual->setFocus();
    return false;
}

bool PerformanceSettingsPage::saveSettings()
{
    if (!m_snapshot || !m_draft)
        return false;
    if (!validateCount(true) || !validateCount(false))
        return false;
    if (*m_draft == m_snapshot->savedChoice && m_snapshot->warnings.empty())
        return true;
    const auto saved = m_client->saveResourceSettings(*m_draft);
    if (saved.hasError())
    {
        showError(saved.error());
        return false;
    }
    m_snapshot = saved.value();
    m_draft = m_snapshot->savedChoice;
    presentSnapshot();
    const bool restartRequired =
        m_snapshot->cpuComputePermitsApplication.state == c::ResourceSettingsApplicationState::PendingRestart ||
        m_snapshot->activeRendersApplication.state == c::ResourceSettingsApplicationState::PendingRestart;
    m_status->setText(restartRequired ? tr("Performance settings saved. Restart Flexraw to apply them.")
                                      : tr("Performance settings saved."));
    return true;
}

void PerformanceSettingsPage::showError(const c::ResourceSettingsError& error)
{
    switch (error.code)
    {
    case c::ResourceSettingsErrorCode::InvalidArgument:
        m_status->setText(tr("Check the Manual values and supported ranges."));
        break;
    case c::ResourceSettingsErrorCode::ReadFailed:
        m_status->setText(tr("Performance settings could not be loaded. They have not been changed."));
        break;
    case c::ResourceSettingsErrorCode::WriteFailed:
        m_status->setText(tr("Performance settings could not be saved. Your inputs are preserved; press OK to retry."));
        break;
    case c::ResourceSettingsErrorCode::UnsupportedVersion:
        m_status->setText(tr("Stored performance settings use an unsupported version and have not been changed."));
        break;
    }
}

}  // namespace flexraw::ui::settings
