#pragma once

#include <optional>
#include <vector>

#include <QWidget>

#include "preset_client.h"

class QLineEdit;
class QListWidget;
class QPushButton;

namespace flexraw::ui::editor
{

class PresetPanel final : public QWidget
{
    Q_OBJECT

public:
    // 목적: Catalog-scoped 사용자 preset의 compact 목록과 command control 구성
    // 입력: parent: Qt 부모 widget
    // 출력: 초기에는 Catalog와 Editor command가 비활성화된 panel
    explicit PresetPanel(QWidget* parent = nullptr);

    // 목적: active Catalog 유무를 preset draft와 목록 command 활성화에 반영
    // 입력: available: active Catalog가 열려 있으면 true
    // 출력: Catalog가 없으면 모든 preset command 비활성화
    void setCatalogAvailable(bool available);

    // 목적: 현재 Editor Photo가 preset 저장·적용 가능한지 control에 반영
    // 입력: available: 처리 가능한 Editor selection이 있으면 true
    // 출력: 저장·적용 control 활성화 상태 갱신
    void setEditorAvailable(bool available);

    // 목적: Product Contract preset snapshot을 category/name 목록으로 투영
    // 입력: presets: 정렬된 Catalog preset, preferredPresetId: refresh 뒤 유지할 optional 선택
    // 출력: geometry parameter를 표시하지 않는 목록과 선택 상태 갱신
    void setPresets(const std::vector<core::client::PresetSnapshot>& presets,
                    std::optional<core::client::ClientPresetId> preferredPresetId = std::nullopt);

    // 목적: 저장 성공 뒤 name draft만 비우고 optional category draft는 유지
    // 입력: 없음
    // 출력: 다음 preset 저장을 위한 name field 초기화
    void clearNameDraft();

signals:
    // 목적: 현재 Editor 보정값을 입력 draft로 저장하도록 Adapter에 요청
    // 입력: name: 표시 이름, category: optional category
    // 출력: MainWindow command handler 호출
    void saveRequested(const QString& name, const QString& category);

    // 목적: 선택 preset을 현재 Editor Photo에 적용하도록 Adapter에 요청
    // 입력: presetId: Catalog-scoped preset identity
    // 출력: MainWindow command handler 호출
    void applyRequested(qint64 presetId);

    // 목적: 선택 preset 삭제 확인을 Adapter에 요청
    // 입력: presetId: Catalog-scoped identity, label: confirmation용 category/name text
    // 출력: MainWindow confirmation handler 호출
    void removeRequested(qint64 presetId, const QString& label);

private:
    // 목적: 현재 Catalog, Editor, draft와 selection에 따라 command 활성화 갱신
    // 입력: 없음
    // 출력: Save/Apply/Delete와 입력 field enabled 상태 갱신
    void updateActions();

    // 목적: 현재 목록 selection의 preset identity 반환
    // 입력: 없음
    // 출력: 선택 항목이 있으면 fixed-width identity, 없으면 nullopt
    [[nodiscard]] std::optional<qint64> selectedPresetId() const;

    QListWidget* m_presetList{nullptr};
    QLineEdit* m_nameEdit{nullptr};
    QLineEdit* m_categoryEdit{nullptr};
    QPushButton* m_saveButton{nullptr};
    QPushButton* m_applyButton{nullptr};
    QPushButton* m_removeButton{nullptr};
    bool m_catalogAvailable{false};
    bool m_editorAvailable{false};
};

}  // namespace flexraw::ui::editor
