#pragma once

#include <QDialog>

#include "editor_settings.h"

class QCheckBox;
class QComboBox;
class QSettings;

namespace flexraw::core::client
{
class ICatalogStartupSettingsClient;
class IExportDefaultsClient;
class IWorkerHealthClient;
class IWorkerHealthEventSource;
class IWorkerProfileClient;
class IRuntimeResourceSettingsClient;
}  // namespace flexraw::core::client

namespace flexraw::ui::settings
{

class ExportDefaultsPage;
class GeneralSettingsPage;
class PerformanceSettingsPage;

class SettingsDialog final : public QDialog
{
    Q_OBJECT

public:
    // 목적: application preference와 product default를 편집하는 Settings window 초기화
    // 입력: settings: application preference 저장소, workerProfileClient: Worker CRUD,
    //       exportDefaultsClient: application Export 기본값 계약, workerHealthClient/eventSource: optional health,
    //       catalogStartupSettingsClient: optional General settings capability, parent: Qt 부모 widget
    //       resourceSettingsClient: dialog보다 오래 사는 optional borrowed Runtime 설정
    // 출력: 상태 복원, 저장 의미 안내와 General/View/Workers/Export page를 포함한 dialog
    explicit SettingsDialog(QSettings& settings,
                            core::client::IWorkerProfileClient& workerProfileClient,
                            core::client::IExportDefaultsClient& exportDefaultsClient,
                            core::client::IWorkerHealthClient* workerHealthClient = nullptr,
                            core::client::IWorkerHealthEventSource* workerHealthEventSource = nullptr,
                            core::client::ICatalogStartupSettingsClient* catalogStartupSettingsClient = nullptr,
                            QWidget* parent = nullptr,
                            core::client::IRuntimeResourceSettingsClient* resourceSettingsClient = nullptr);

    // 목적: dialog에서 현재 선택된 adjustment presentation 반환
    // 입력: 없음
    // 출력: Classic 또는 Relative style
    [[nodiscard]] editor::AdjustmentControlStyle adjustmentControlStyle() const;

    // 목적: dialog에서 현재 선택된 workspace presentation 반환
    // 입력: 없음
    // 출력: Docked 또는 EdgeDrawer mode
    [[nodiscard]] WorkspaceLayoutMode workspaceLayoutMode() const;

    // 목적: dialog에서 drawer motion/effect 감소 선택 반환
    // 입력: 없음
    // 출력: motion/effect 감소가 선택됐으면 true
    [[nodiscard]] bool reduceMotionAndEffects() const;

private:
    QSettings& m_settings;
    QComboBox* m_adjustmentControlStyleComboBox{nullptr};
    QComboBox* m_workspaceLayoutModeComboBox{nullptr};
    QCheckBox* m_reduceMotionAndEffectsCheckBox{nullptr};
    GeneralSettingsPage* m_generalSettingsPage{nullptr};
    ExportDefaultsPage* m_exportDefaultsPage{nullptr};
    PerformanceSettingsPage* m_performanceSettingsPage{nullptr};
};

}  // namespace flexraw::ui::settings
