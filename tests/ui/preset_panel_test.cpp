#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QToolButton>

#include <gtest/gtest.h>

#include "preset_panel.h"

namespace flexraw::ui::editor
{
namespace
{

// 목적: PresetPanel projection test용 최소 Product Contract snapshot 구성
// 입력: id: Catalog-scoped identity, name/category: UTF-8 표시 metadata
// 출력: 기본 Develop parameter를 가진 preset snapshot
[[nodiscard]] core::client::PresetSnapshot makePreset(std::int64_t id, std::string name, std::string category)
{
    return {{id}, std::move(name), std::move(category), {}, 0, 0};
}

TEST(PresetPanelTest, StartsCollapsedAndTogglesContentLikeAdjustmentSections)
{
    PresetPanel panel;
    auto* toggle = panel.findChild<QToolButton*>(QStringLiteral("presetSectionToggleButton"));
    auto* content = panel.findChild<QWidget*>(QStringLiteral("presetSectionContent"));
    ASSERT_NE(nullptr, toggle);
    ASSERT_NE(nullptr, content);
    EXPECT_FALSE(toggle->isChecked());
    EXPECT_EQ(Qt::RightArrow, toggle->arrowType());
    EXPECT_TRUE(content->isHidden());

    toggle->click();
    EXPECT_TRUE(toggle->isChecked());
    EXPECT_EQ(Qt::DownArrow, toggle->arrowType());
    EXPECT_FALSE(content->isHidden());

    toggle->click();
    EXPECT_FALSE(toggle->isChecked());
    EXPECT_EQ(Qt::RightArrow, toggle->arrowType());
    EXPECT_TRUE(content->isHidden());
}

TEST(PresetPanelTest, CommandButtonsKeepFullLabelWidthAtMinimumDrawerWidth)
{
    PresetPanel panel;
    panel.findChild<QToolButton*>(QStringLiteral("presetSectionToggleButton"))->click();
    panel.resize(200, panel.sizeHint().height());
    panel.show();
    for (const char* name : {"saveCurrentPresetButton", "applyPresetButton", "removePresetButton"})
    {
        auto* button = panel.findChild<QPushButton*>(QString::fromLatin1(name));
        ASSERT_NE(nullptr, button) << name;
        const int labelWidth = button->fontMetrics().horizontalAdvance(button->text());
        EXPECT_GE(button->width(), labelWidth) << name;
        EXPECT_GE(button->width(), button->minimumSizeHint().width()) << name;
    }
}

TEST(PresetPanelTest, EnablesCommandsFromCatalogEditorDraftAndSelection)
{
    PresetPanel panel;
    auto* list = panel.findChild<QListWidget*>(QStringLiteral("presetList"));
    auto* name = panel.findChild<QLineEdit*>(QStringLiteral("presetNameEdit"));
    auto* category = panel.findChild<QLineEdit*>(QStringLiteral("presetCategoryEdit"));
    auto* save = panel.findChild<QPushButton*>(QStringLiteral("saveCurrentPresetButton"));
    auto* apply = panel.findChild<QPushButton*>(QStringLiteral("applyPresetButton"));
    auto* remove = panel.findChild<QPushButton*>(QStringLiteral("removePresetButton"));
    ASSERT_NE(nullptr, list);
    ASSERT_NE(nullptr, name);
    ASSERT_NE(nullptr, category);
    ASSERT_NE(nullptr, save);
    ASSERT_NE(nullptr, apply);
    ASSERT_NE(nullptr, remove);
    EXPECT_FALSE(list->isEnabled());
    EXPECT_FALSE(save->isEnabled());
    EXPECT_FALSE(apply->isEnabled());
    EXPECT_FALSE(remove->isEnabled());

    panel.setPresets({makePreset(11, "Warm", "Portrait"), makePreset(22, "Clean", "")});
    panel.setCatalogAvailable(true);
    EXPECT_TRUE(list->isEnabled());
    EXPECT_FALSE(apply->isEnabled());
    EXPECT_TRUE(remove->isEnabled());

    panel.setEditorAvailable(true);
    name->setText(QStringLiteral("  Evening  "));
    category->setText(QStringLiteral("  Film  "));
    EXPECT_TRUE(save->isEnabled());
    EXPECT_TRUE(apply->isEnabled());

    QString savedName;
    QString savedCategory;
    qint64 appliedId = 0;
    qint64 removedId = 0;
    QString removedLabel;
    QObject::connect(&panel, &PresetPanel::saveRequested, [&](const QString& value, const QString& group) {
        savedName = value;
        savedCategory = group;
    });
    QObject::connect(&panel, &PresetPanel::applyRequested, [&](qint64 id) { appliedId = id; });
    QObject::connect(&panel, &PresetPanel::removeRequested, [&](qint64 id, const QString& label) {
        removedId = id;
        removedLabel = label;
    });

    save->click();
    apply->click();
    remove->click();
    EXPECT_EQ(QStringLiteral("Evening"), savedName);
    EXPECT_EQ(QStringLiteral("Film"), savedCategory);
    EXPECT_EQ(11, appliedId);
    EXPECT_EQ(11, removedId);
    EXPECT_EQ(QStringLiteral("Portrait / Warm"), removedLabel);
}

TEST(PresetPanelTest, PreservesPreferredSelectionAndOnlyClearsNameDraft)
{
    PresetPanel panel;
    auto* list = panel.findChild<QListWidget*>(QStringLiteral("presetList"));
    auto* name = panel.findChild<QLineEdit*>(QStringLiteral("presetNameEdit"));
    auto* category = panel.findChild<QLineEdit*>(QStringLiteral("presetCategoryEdit"));
    auto* save = panel.findChild<QPushButton*>(QStringLiteral("saveCurrentPresetButton"));
    ASSERT_NE(nullptr, list);
    ASSERT_NE(nullptr, name);
    ASSERT_NE(nullptr, category);
    ASSERT_NE(nullptr, save);

    panel.setCatalogAvailable(true);
    panel.setEditorAvailable(true);
    panel.setPresets({makePreset(11, "Warm", "Portrait"), makePreset(22, "Clean", "")},
                     core::client::ClientPresetId{22});
    ASSERT_NE(nullptr, list->currentItem());
    EXPECT_EQ(22, list->currentItem()->data(Qt::UserRole).toLongLong());

    name->setText(QStringLiteral("Another"));
    category->setText(QStringLiteral("Portrait"));
    panel.clearNameDraft();
    EXPECT_TRUE(name->text().isEmpty());
    EXPECT_EQ(QStringLiteral("Portrait"), category->text());
    EXPECT_FALSE(save->isEnabled());
}

}  // namespace
}  // namespace flexraw::ui::editor
