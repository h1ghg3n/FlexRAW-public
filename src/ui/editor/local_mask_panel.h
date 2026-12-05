#pragma once

#include <optional>
#include <vector>

#include <QWidget>

#include "editor_client.h"

class QCheckBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;
class QSlider;
class QVBoxLayout;

namespace flexraw::ui::editor
{

struct LocalMaskReadiness
{
    bool entryAllowed{false};
    bool entered{false};
    bool parentReady{false};
    bool mutationReady{false};
    bool ownDraft{false};
};

class LocalMaskPanel final : public QWidget
{
    Q_OBJECT

public:
    // 목적: Product authority를 소유하지 않는 local mask control 생성
    // 입력: parent: Qt widget owner
    // 출력: 독립 list와 draft action panel
    explicit LocalMaskPanel(QWidget* parent = nullptr);

    // 목적: authoritative snapshot과 GUI 선택/준비 상태를 command echo 없이 표시
    // 입력: snapshot, selected, readiness: 받은 상태, error: localized 오류
    // 출력: list/action/value 표시 갱신
    void present(const core::client::EditorSnapshot& snapshot,
                 std::optional<core::types::LocalMaskId> selected,
                 const LocalMaskReadiness& readiness,
                 const QString& error = {});

    // 목적: 입력 중 EV를 product float 표현 범위에서 검사
    // 입력: 없음
    // 출력: finite float 또는 잘못된 입력의 빈 값
    [[nodiscard]] std::optional<float> exposureValue() const;

signals:
    // 목적: 독립 tool consumer의 선택 전달
    // 입력: enabled: 사용자 선택
    // 출력: owner command 요청
    void toolRequested(bool enabled);
    // 목적: 새 shape draft 시작 요청
    // 입력: kind: 지원 shape
    // 출력: begin command 요청
    void addRequested(core::client::NewLocalMaskKind kind);
    // 목적: GUI list 선택 전달
    // 입력: id: Runtime UUID
    // 출력: GUI 선택 갱신 요청
    void selectionRequested(core::types::LocalMaskId id);
    // 목적: 선택된 mask의 draft 요청
    // 입력: 없음
    // 출력: begin command 요청
    void editRequested();
    // 목적: finite EV 입력 전달
    // 입력: exposureEv: local EV
    // 출력: draft patch 요청
    void exposureRequested(float exposureEv);
    // 목적: selected mask 활성 선택 전달
    // 입력: enabled: 사용자 선택
    // 출력: discrete command 요청
    void enabledRequested(bool enabled);
    // 목적: selected mask 삭제 요청
    // 입력: 없음
    // 출력: discrete command 요청
    void deleteRequested();
    // 목적: selected mask 순서 이동 요청
    // 입력: offset: 인접 이동량
    // 출력: 전체 permutation 조립 요청
    void moveRequested(int offset);
    // 목적: 명시적 draft 확정 요청
    // 입력: 없음
    // 출력: commit command 요청
    void applyRequested();
    // 목적: 명시적 draft 폐기 요청
    // 입력: 없음
    // 출력: cancel command 요청
    void cancelRequested();
    // 목적: aggregate history undo 요청
    // 입력: 없음
    // 출력: Runtime history command 요청
    void undoRequested();
    // 목적: aggregate history redo 요청
    // 입력: 없음
    // 출력: Runtime history command 요청
    void redoRequested();

private:
    // 목적: 숫자 입력과 같은 draft EV를 편집하는 GUI slider 구성
    // 입력: layout: panel이 소유하는 layout
    // 출력: 초기 ±5 EV presentation window와 pointer/keyboard 연결
    void initializeExposureSlider(QVBoxLayout& layout);
    // 목적: finite EV를 제한하지 않고 slider window와 표시 위치 동기화
    // 입력: exposure: 표시할 EV
    // 출력: command echo나 int overflow 없이 slider 위치 갱신
    void synchronizeExposureSlider(float exposure);
    // 목적: finite float 경계도 기존 숫자 입력으로 다시 읽을 수 있게 표시
    // 입력: exposure: Product float EV
    // 출력: 보통은 간결한 숫자, 표현 경계에서는 정확한 double 문자열
    [[nodiscard]] QString exposureText(float exposure) const;
    // 목적: 선택 ID를 list row와 대조
    // 입력: selected: Runtime-issued ID
    // 출력: 해당 row 또는 -1
    [[nodiscard]] int selectedRow(std::optional<core::types::LocalMaskId> selected) const;

    QListWidget* m_list;
    QLineEdit* m_exposure;
    QSlider* m_exposureSlider;
    double m_sliderExtent{5.0};
    QCheckBox* m_enabled;
    QLabel* m_status;
    QLabel* m_error;
    QPushButton* m_tool;
    QPushButton* m_linear;
    QPushButton* m_radial;
    QPushButton* m_edit;
    QPushButton* m_delete;
    QPushButton* m_up;
    QPushButton* m_down;
    QPushButton* m_apply;
    QPushButton* m_cancel;
    QPushButton* m_undo;
    QPushButton* m_redo;
    std::vector<core::types::LocalMaskId> m_ids;
    std::optional<core::types::LocalMaskId> m_selected;
    std::uint64_t m_sessionId{0};
    float m_displayedExposure{0.0F};
    bool m_entered{false};
};

}  // namespace flexraw::ui::editor
