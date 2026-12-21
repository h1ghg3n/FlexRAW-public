#include "preset_panel.h"

#include <cstddef>

#include <QHBoxLayout>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QSignalBlocker>
#include <QToolButton>
#include <QVBoxLayout>

namespace flexraw::ui::editor
{
namespace
{

// 목적: UTF-8 Product Contract 문자열을 Qt presentation 문자열로 변환
// 입력: value: byte length가 보존된 UTF-8 string
// 출력: 같은 Unicode text를 보유한 QString
[[nodiscard]] QString fromClientString(const std::string& value)
{
    return QString::fromUtf8(value.data(), static_cast<qsizetype>(value.size()));
}

}  // namespace

// 목적: Catalog-scoped 사용자 preset의 compact 목록과 command control 구성
// 입력: parent: Qt 부모 widget
// 출력: 초기에는 Catalog와 Editor command가 비활성화된 panel
PresetPanel::PresetPanel(QWidget* parent) : QWidget(parent)
{
    setObjectName(QStringLiteral("presetPanel"));
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(8, 6, 8, 6);
    layout->setSpacing(4);

    auto* sectionToggle = new QToolButton(this);
    sectionToggle->setObjectName(QStringLiteral("presetSectionToggleButton"));
    sectionToggle->setText(tr("Presets"));
    sectionToggle->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    sectionToggle->setArrowType(Qt::RightArrow);
    sectionToggle->setCheckable(true);
    sectionToggle->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    layout->addWidget(sectionToggle);

    auto* sectionContent = new QWidget(this);
    sectionContent->setObjectName(QStringLiteral("presetSectionContent"));
    auto* contentLayout = new QVBoxLayout(sectionContent);
    contentLayout->setContentsMargins({});
    contentLayout->setSpacing(4);
    sectionContent->setVisible(false);
    layout->addWidget(sectionContent);

    m_presetList = new QListWidget(sectionContent);
    m_presetList->setObjectName(QStringLiteral("presetList"));
    m_presetList->setSelectionMode(QAbstractItemView::SingleSelection);
    m_presetList->setMaximumHeight(112);
    m_presetList->setAccessibleName(tr("Catalog presets"));
    contentLayout->addWidget(m_presetList);

    m_nameEdit = new QLineEdit(sectionContent);
    m_nameEdit->setObjectName(QStringLiteral("presetNameEdit"));
    m_nameEdit->setPlaceholderText(tr("Preset name"));
    m_nameEdit->setAccessibleName(tr("Preset name"));
    contentLayout->addWidget(m_nameEdit);

    m_categoryEdit = new QLineEdit(sectionContent);
    m_categoryEdit->setObjectName(QStringLiteral("presetCategoryEdit"));
    m_categoryEdit->setPlaceholderText(tr("Category (optional)"));
    m_categoryEdit->setAccessibleName(tr("Preset category"));
    contentLayout->addWidget(m_categoryEdit);

    // 좁은 drawer와 폭이 넓은 기본 글꼴(Linux)에서도 label이 생략되지 않도록 한 줄에 button을 두 개까지만 둡니다.
    // Save는 위 이름/분류 입력에, Apply/Delete는 목록 선택에 대응합니다.
    m_saveButton = new QPushButton(tr("Save"), sectionContent);
    m_saveButton->setObjectName(QStringLiteral("saveCurrentPresetButton"));
    contentLayout->addWidget(m_saveButton);
    auto* selectionCommandLayout = new QHBoxLayout();
    selectionCommandLayout->setContentsMargins(0, 0, 0, 0);
    m_applyButton = new QPushButton(tr("Apply"), sectionContent);
    m_applyButton->setObjectName(QStringLiteral("applyPresetButton"));
    m_removeButton = new QPushButton(tr("Delete"), sectionContent);
    m_removeButton->setObjectName(QStringLiteral("removePresetButton"));
    selectionCommandLayout->addWidget(m_applyButton);
    selectionCommandLayout->addWidget(m_removeButton);
    contentLayout->addLayout(selectionCommandLayout);

    connect(sectionToggle, &QToolButton::toggled, this, [sectionToggle, sectionContent](bool expanded) {
        sectionContent->setVisible(expanded);
        sectionToggle->setArrowType(expanded ? Qt::DownArrow : Qt::RightArrow);
    });

    connect(m_nameEdit, &QLineEdit::textChanged, this, [this] { updateActions(); });
    connect(m_presetList, &QListWidget::currentItemChanged, this, [this] { updateActions(); });
    connect(m_saveButton, &QPushButton::clicked, this, [this] {
        emit saveRequested(m_nameEdit->text().trimmed(), m_categoryEdit->text().trimmed());
    });
    connect(m_applyButton, &QPushButton::clicked, this, [this] {
        if (const std::optional<qint64> presetId = selectedPresetId(); presetId.has_value())
        {
            emit applyRequested(*presetId);
        }
    });
    connect(m_removeButton, &QPushButton::clicked, this, [this] {
        if (const std::optional<qint64> presetId = selectedPresetId(); presetId.has_value())
        {
            emit removeRequested(*presetId, m_presetList->currentItem()->text());
        }
    });
    updateActions();
}

// 목적: active Catalog 유무를 preset draft와 목록 command 활성화에 반영
// 입력: available: active Catalog가 열려 있으면 true
// 출력: Catalog가 없으면 모든 preset command 비활성화
void PresetPanel::setCatalogAvailable(bool available)
{
    m_catalogAvailable = available;
    updateActions();
}

// 목적: 현재 Editor Photo가 preset 저장·적용 가능한지 control에 반영
// 입력: available: 처리 가능한 Editor selection이 있으면 true
// 출력: 저장·적용 control 활성화 상태 갱신
void PresetPanel::setEditorAvailable(bool available)
{
    m_editorAvailable = available;
    updateActions();
}

// 목적: Product Contract preset snapshot을 category/name 목록으로 투영
// 입력: presets: 정렬된 Catalog preset, preferredPresetId: refresh 뒤 유지할 optional 선택
// 출력: geometry parameter를 표시하지 않는 목록과 선택 상태 갱신
void PresetPanel::setPresets(const std::vector<core::client::PresetSnapshot>& presets,
                             std::optional<core::client::ClientPresetId> preferredPresetId)
{
    const QSignalBlocker blocker(m_presetList);
    m_presetList->clear();
    int preferredIndex = -1;
    for (const core::client::PresetSnapshot& preset : presets)
    {
        const QString name = fromClientString(preset.name);
        const QString category = fromClientString(preset.category);
        const QString label = category.isEmpty() ? name : tr("%1 / %2").arg(category, name);
        auto* item = new QListWidgetItem(label, m_presetList);
        item->setData(Qt::UserRole, static_cast<qlonglong>(preset.presetId.value));
        item->setToolTip(label);
        if (preferredPresetId.has_value() && preset.presetId == *preferredPresetId)
        {
            preferredIndex = m_presetList->count() - 1;
        }
    }
    if (m_presetList->count() > 0)
    {
        m_presetList->setCurrentRow(preferredIndex >= 0 ? preferredIndex : 0);
    }
    updateActions();
}

// 목적: 저장 성공 뒤 name draft만 비우고 optional category draft는 유지
// 입력: 없음
// 출력: 다음 preset 저장을 위한 name field 초기화
void PresetPanel::clearNameDraft()
{
    m_nameEdit->clear();
}

// 목적: 현재 Catalog, Editor, draft와 selection에 따라 command 활성화 갱신
// 입력: 없음
// 출력: Save/Apply/Delete와 입력 field enabled 상태 갱신
void PresetPanel::updateActions()
{
    const bool hasSelection = selectedPresetId().has_value();
    const bool canEditCurrent = m_catalogAvailable && m_editorAvailable;
    m_presetList->setEnabled(m_catalogAvailable);
    m_nameEdit->setEnabled(canEditCurrent);
    m_categoryEdit->setEnabled(canEditCurrent);
    m_saveButton->setEnabled(canEditCurrent && !m_nameEdit->text().trimmed().isEmpty());
    m_applyButton->setEnabled(canEditCurrent && hasSelection);
    m_removeButton->setEnabled(m_catalogAvailable && hasSelection);
}

// 목적: 현재 목록 selection의 preset identity 반환
// 입력: 없음
// 출력: 선택 항목이 있으면 fixed-width identity, 없으면 nullopt
std::optional<qint64> PresetPanel::selectedPresetId() const
{
    const QListWidgetItem* item = m_presetList->currentItem();
    return item == nullptr ? std::nullopt : std::optional<qint64>{item->data(Qt::UserRole).toLongLong()};
}

}  // namespace flexraw::ui::editor
