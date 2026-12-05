#pragma once

#include <optional>

#include <QWidget>

#include "runtime_resource_settings_client.h"

class QComboBox;
class QGroupBox;
class QLabel;
class QLineEdit;

namespace flexraw::ui::settings
{

class PerformanceSettingsPage final : public QWidget
{
    Q_OBJECT

public:
    // 목적: Runtime 설정을 복사한 dialog-local draft와 실제 적용 상태 표시
    // 입력: client: page보다 오래 사는 같은 Runtime의 borrowed client, parent: Qt owner
    // 출력: 계산·저장 authority를 생성하지 않는 Performance page
    explicit PerformanceSettingsPage(core::client::IRuntimeResourceSettingsClient& client, QWidget* parent = nullptr);

    // 목적: 명시 OK에서만 변경 또는 fallback repair를 저장
    // 입력: 없음
    // 출력: 성공 또는 변경 없음이면 true; 실패 시 draft와 입력 보존
    [[nodiscard]] bool saveSettings();

private:
    struct CountControls
    {
        QGroupBox* group{nullptr};
        QComboBox* mode{nullptr};
        QLineEdit* manual{nullptr};
        QLabel* range{nullptr};
        QLabel* recommendation{nullptr};
        QLabel* saved{nullptr};
        QLabel* startup{nullptr};
        QLabel* effective{nullptr};
        QLabel* application{nullptr};
        QLabel* scopes{nullptr};
        bool manualInitialized{false};
    };
    // 목적: 두 count 축의 구체 control과 read-only 상태 행 구성
    // 입력: cpu: CPU 또는 Local Export 축
    // 출력: 생성한 group과 control refs
    [[nodiscard]] CountControls createCountControls(bool cpu);
    // 목적: 최초 Manual 선택에만 추천을 사용하고 기존 remembered 값 보존
    // 입력: cpu: 변경된 축
    // 출력: 저장하지 않은 draft와 editable 상태 갱신
    void changeMode(bool cpu);
    // 목적: 유효한 uint32 숫자만 dialog-local remembered 값에 반영
    // 입력: cpu: 편집한 축
    // 출력: Runtime command 없이 draft 갱신
    void editManual(bool cpu);
    // 목적: owner snapshot을 controls와 source/application 표시로 투영
    // 입력: 없음
    // 출력: command echo 없이 두 축과 fallback warning 갱신
    void presentSnapshot();
    // 목적: 특정 count 축의 saved/startup/effective/applied 구분 표시
    // 입력: cpu: 표시할 축
    // 출력: Runtime이 확인한 값과 scope만 표시
    void presentCount(bool cpu);
    // 목적: 값이나 focus를 덮지 않고 미저장 상태와 입력 오류 갱신
    // 입력: 없음
    // 출력: 실제 적용 상태와 별개인 dialog-local 상태 문구
    void refreshDraftStatus();
    // 목적: 실제 제공된 범위에 대해 현재 Manual text의 유효성 확인
    // 입력: cpu: 검사할 축
    // 출력: 저장 가능한 UI 입력이면 true
    [[nodiscard]] bool isManualInputValid(bool cpu) const;
    // 목적: save 전 Manual 입력과 실제 제공된 실행 범위 검사
    // 입력: cpu: 검사할 축
    // 출력: 유효한 draft이면 true; 잘못된 text는 보존
    [[nodiscard]] bool validateCount(bool cpu);
    // 목적: typed Runtime 오류를 사용자 언어로 표시
    // 입력: error: diagnostic 문자열을 포함할 수 있는 Runtime 오류
    // 출력: technical message를 노출하지 않는 상태 안내
    void showError(const core::client::ResourceSettingsError& error);
    // 목적: Auto/Manual 선택을 remembered 값과 함께 표시
    // 입력: choice: 받은 사용자 선택
    // 출력: locale 적용 사용자 문구
    [[nodiscard]] QString choiceText(const core::client::ResourceLimitChoice& choice) const;
    // 목적: 필드별 설정 source를 사용자 문구로 변환
    // 입력: source: Runtime이 정한 source
    // 출력: Default/Saved/Launch override 설명
    [[nodiscard]] QString sourceText(core::client::ResourceSettingsValueSource source) const;

    core::client::IRuntimeResourceSettingsClient* m_client;
    std::optional<core::client::RuntimeResourceSettingsSnapshot> m_snapshot;
    std::optional<core::client::RuntimeResourceSettingsChoice> m_draft;
    CountControls m_cpu;
    CountControls m_local;
    QLabel* m_status{nullptr};
    QLabel* m_warnings{nullptr};
};

}  // namespace flexraw::ui::settings
