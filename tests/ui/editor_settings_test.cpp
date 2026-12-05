#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSettings>
#include <QSpinBox>
#include <QTabWidget>
#include <QTemporaryDir>

#include <gtest/gtest.h>

#include "editor_settings.h"
#include "qt_export_settings_adapter.h"
#include "qt_worker_profile_settings_adapter.h"
#include "settings_dialog.h"

namespace flexraw::ui::settings
{
namespace
{

TEST(EditorSettingsTest, DefaultsToClassicAndPersistsRelativeStyle)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    QSettings storage(QDir(directory.path()).filePath(QStringLiteral("settings.ini")), QSettings::IniFormat);
    EditorSettings settings(storage);

    EXPECT_EQ(editor::AdjustmentControlStyle::Classic, settings.loadAdjustmentControlStyle());

    settings.saveAdjustmentControlStyle(editor::AdjustmentControlStyle::Relative);

    EXPECT_EQ(editor::AdjustmentControlStyle::Relative, settings.loadAdjustmentControlStyle());
}

TEST(EditorSettingsTest, InvalidStoredStyleFallsBackToClassic)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    QSettings storage(QDir(directory.path()).filePath(QStringLiteral("settings.ini")), QSettings::IniFormat);
    storage.setValue(QStringLiteral("ui/adjustmentControlStyle"), 99);

    EXPECT_EQ(editor::AdjustmentControlStyle::Classic, EditorSettings(storage).loadAdjustmentControlStyle());
}

TEST(EditorSettingsTest, DefaultsWorkspaceToDockedAndValidatesStoredPreferences)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    QSettings storage(QDir(directory.path()).filePath(QStringLiteral("settings.ini")), QSettings::IniFormat);
    EditorSettings settings(storage);

    EXPECT_EQ(WorkspaceLayoutMode::Docked, settings.loadWorkspaceLayoutMode());
    EXPECT_FALSE(settings.loadReduceMotionAndEffects());

    settings.saveWorkspaceLayoutMode(WorkspaceLayoutMode::EdgeDrawer);
    settings.saveReduceMotionAndEffects(true);
    EXPECT_EQ(WorkspaceLayoutMode::EdgeDrawer, settings.loadWorkspaceLayoutMode());
    EXPECT_TRUE(settings.loadReduceMotionAndEffects());

    storage.setValue(QStringLiteral("ui/workspaceLayoutMode"), 99);
    EXPECT_EQ(WorkspaceLayoutMode::Docked, settings.loadWorkspaceLayoutMode());
}

TEST(EditorSettingsTest, PersistsAndValidatesDrawerWorkspaceState)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    QSettings storage(QDir(directory.path()).filePath(QStringLiteral("settings.ini")), QSettings::IniFormat);
    EditorSettings settings(storage);

    const DrawerWorkspaceState defaults = settings.loadDrawerWorkspaceState();
    EXPECT_TRUE(defaults.catalogOpen);
    EXPECT_TRUE(defaults.adjustmentsOpen);
    EXPECT_EQ(280, defaults.catalogWidth);
    EXPECT_EQ(280, defaults.adjustmentsWidth);
    EXPECT_EQ(WorkspaceDrawer::Catalog, defaults.lastActive);

    const DrawerWorkspaceState saved{false, true, 340, 300, WorkspaceDrawer::Adjustments};
    settings.saveDrawerWorkspaceState(saved);
    EXPECT_EQ(saved, settings.loadDrawerWorkspaceState());

    storage.setValue(QStringLiteral("ui/edgeDrawer/catalogWidth"), -1);
    storage.setValue(QStringLiteral("ui/edgeDrawer/adjustmentsWidth"), 9999);
    storage.setValue(QStringLiteral("ui/edgeDrawer/lastActive"), 99);
    const DrawerWorkspaceState repaired = settings.loadDrawerWorkspaceState();
    EXPECT_EQ(280, repaired.catalogWidth);
    EXPECT_EQ(280, repaired.adjustmentsWidth);
    EXPECT_EQ(WorkspaceDrawer::Catalog, repaired.lastActive);
}

TEST(SettingsDialogTest, LoadsAndSavesAcceptedAdjustmentStyle)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    QSettings storage(QDir(directory.path()).filePath(QStringLiteral("settings.ini")), QSettings::IniFormat);
    EditorSettings(storage).saveAdjustmentControlStyle(editor::AdjustmentControlStyle::Relative);
    QtWorkerProfileSettingsAdapter workerProfiles(storage);
    QtExportSettingsAdapter exportDefaults(storage);
    SettingsDialog dialog(storage, workerProfiles, exportDefaults);
    QComboBox* styleCombo = dialog.findChild<QComboBox*>(QStringLiteral("adjustmentControlStyleComboBox"));
    QDialogButtonBox* buttons = dialog.findChild<QDialogButtonBox*>();
    ASSERT_NE(nullptr, styleCombo);
    ASSERT_NE(nullptr, buttons);
    EXPECT_EQ(static_cast<int>(editor::AdjustmentControlStyle::Relative), styleCombo->currentData().toInt());

    styleCombo->setCurrentIndex(styleCombo->findData(static_cast<int>(editor::AdjustmentControlStyle::Classic)));
    buttons->button(QDialogButtonBox::Ok)->click();

    EXPECT_EQ(QDialog::Accepted, dialog.result());
    EXPECT_EQ(editor::AdjustmentControlStyle::Classic, EditorSettings(storage).loadAdjustmentControlStyle());
}

TEST(SettingsDialogTest, LoadsAndSavesWorkspacePresentationPreferences)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    QSettings storage(QDir(directory.path()).filePath(QStringLiteral("settings.ini")), QSettings::IniFormat);
    EditorSettings settings(storage);
    settings.saveWorkspaceLayoutMode(WorkspaceLayoutMode::EdgeDrawer);
    settings.saveReduceMotionAndEffects(true);
    QtWorkerProfileSettingsAdapter workerProfiles(storage);
    QtExportSettingsAdapter exportDefaults(storage);
    SettingsDialog dialog(storage, workerProfiles, exportDefaults);
    QComboBox* layoutMode = dialog.findChild<QComboBox*>(QStringLiteral("workspaceLayoutModeComboBox"));
    QCheckBox* reduceMotion = dialog.findChild<QCheckBox*>(QStringLiteral("reduceMotionAndEffectsCheckBox"));
    QDialogButtonBox* buttons = dialog.findChild<QDialogButtonBox*>();
    ASSERT_NE(nullptr, layoutMode);
    ASSERT_NE(nullptr, reduceMotion);
    ASSERT_NE(nullptr, buttons);
    EXPECT_EQ(static_cast<int>(WorkspaceLayoutMode::EdgeDrawer), layoutMode->currentData().toInt());
    EXPECT_TRUE(reduceMotion->isChecked());

    layoutMode->setCurrentIndex(layoutMode->findData(static_cast<int>(WorkspaceLayoutMode::Docked)));
    reduceMotion->setChecked(false);
    buttons->button(QDialogButtonBox::Ok)->click();

    EXPECT_EQ(WorkspaceLayoutMode::Docked, settings.loadWorkspaceLayoutMode());
    EXPECT_FALSE(settings.loadReduceMotionAndEffects());
}

TEST(SettingsDialogTest, PresentsReleaseInformationAndRestoresLastPage)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    QSettings storage(QDir(directory.path()).filePath(QStringLiteral("settings.ini")), QSettings::IniFormat);
    QtWorkerProfileSettingsAdapter workerProfiles(storage);
    QtExportSettingsAdapter exportDefaults(storage);
    {
        SettingsDialog dialog(storage, workerProfiles, exportDefaults);
        QTabWidget* tabs = dialog.findChild<QTabWidget*>(QStringLiteral("settingsTabs"));
        QLabel* workerSaveBehavior = dialog.findChild<QLabel*>(QStringLiteral("workerProfileSaveBehaviorLabel"));
        ASSERT_NE(nullptr, tabs);
        ASSERT_NE(nullptr, workerSaveBehavior);
        EXPECT_TRUE(workerSaveBehavior->text().contains(QStringLiteral("immediately"), Qt::CaseInsensitive));

        int workerPageIndex = -1;
        for (int index = 0; index < tabs->count(); ++index)
        {
            if (tabs->widget(index)->objectName() == QStringLiteral("workerProfilesPage"))
            {
                workerPageIndex = index;
                break;
            }
        }
        ASSERT_GE(workerPageIndex, 0);
        tabs->setCurrentIndex(workerPageIndex);
        dialog.reject();
    }

    SettingsDialog restoredDialog(storage, workerProfiles, exportDefaults);
    QTabWidget* restoredTabs = restoredDialog.findChild<QTabWidget*>(QStringLiteral("settingsTabs"));
    ASSERT_NE(nullptr, restoredTabs);
    ASSERT_NE(nullptr, restoredTabs->currentWidget());
    EXPECT_EQ(QStringLiteral("workerProfilesPage"), restoredTabs->currentWidget()->objectName());
}

TEST(SettingsDialogTest, CreatesWorkerProfileThroughQtFreeClient)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    QSettings storage(QDir(directory.path()).filePath(QStringLiteral("settings.ini")), QSettings::IniFormat);
    QtWorkerProfileSettingsAdapter workerProfiles(storage);
    QtExportSettingsAdapter exportDefaults(storage);
    SettingsDialog dialog(storage, workerProfiles, exportDefaults);
    QPushButton* newButton = dialog.findChild<QPushButton*>(QStringLiteral("workerProfileNewButton"));
    QPushButton* saveButton = dialog.findChild<QPushButton*>(QStringLiteral("workerProfileSaveButton"));
    QLineEdit* nameEdit = dialog.findChild<QLineEdit*>(QStringLiteral("workerProfileNameEdit"));
    QLineEdit* hostEdit = dialog.findChild<QLineEdit*>(QStringLiteral("workerProfileHostEdit"));
    QSpinBox* portSpinBox = dialog.findChild<QSpinBox*>(QStringLiteral("workerProfilePortSpinBox"));
    ASSERT_NE(nullptr, newButton);
    ASSERT_NE(nullptr, saveButton);
    ASSERT_NE(nullptr, nameEdit);
    ASSERT_NE(nullptr, hostEdit);
    ASSERT_NE(nullptr, portSpinBox);

    newButton->click();
    nameEdit->setText(QStringLiteral("Remote Worker"));
    hostEdit->setText(QStringLiteral("192.168.1.90"));
    portSpinBox->setValue(48000);
    saveButton->click();

    const core::client::WorkerProfileListResult profiles = workerProfiles.listWorkerProfiles();
    ASSERT_TRUE(profiles.hasValue());
    ASSERT_EQ(2U, profiles.value().size());
    EXPECT_EQ("Remote Worker", profiles.value().back().displayName);
    EXPECT_EQ("192.168.1.90", profiles.value().back().host);
    EXPECT_EQ(48000, profiles.value().back().port);
}

}  // namespace
}  // namespace flexraw::ui::settings
