#include "editor_settings.h"

#include <algorithm>

namespace flexraw::ui::settings
{
namespace
{
constexpr int DefaultDrawerWidth = 280;
constexpr int MinimumDrawerWidth = 120;
constexpr int MaximumCatalogWidth = 360;
constexpr int MaximumAdjustmentsWidth = 320;

// 목적: QSettings의 drawer 너비를 유효 범위로 변환
// 입력: settings/key와 기본값 및 최대값
// 출력: 변환 실패 또는 범위 이탈이면 기본값, 아니면 저장된 너비
[[nodiscard]] int loadDrawerWidth(const QSettings& settings, const QString& key, int maximum)
{
    bool converted = false;
    const int width = settings.value(key, DefaultDrawerWidth).toInt(&converted);
    return converted && width >= MinimumDrawerWidth && width <= maximum ? width : DefaultDrawerWidth;
}
}  // namespace

// 목적: 지정한 application settings에 접근하는 editor UI preference 저장소 초기화
// 입력: settings: 소유권을 유지하는 Qt settings 객체
// 출력: 초기화된 EditorSettings 객체
EditorSettings::EditorSettings(QSettings& settings) : m_settings(settings) {}

// 목적: 저장된 adjustment presentation preference를 검증하여 복원
// 입력: 없음
// 출력: 저장값이 없거나 손상됐으면 Classic, 아니면 저장된 style
editor::AdjustmentControlStyle EditorSettings::loadAdjustmentControlStyle() const
{
    m_settings.beginGroup(QStringLiteral("ui"));
    bool converted = false;
    const int stored =
        m_settings
            .value(QStringLiteral("adjustmentControlStyle"), static_cast<int>(editor::AdjustmentControlStyle::Classic))
            .toInt(&converted);
    m_settings.endGroup();
    if (!converted || stored < static_cast<int>(editor::AdjustmentControlStyle::Classic) ||
        stored > static_cast<int>(editor::AdjustmentControlStyle::Relative))
    {
        return editor::AdjustmentControlStyle::Classic;
    }
    return static_cast<editor::AdjustmentControlStyle>(stored);
}

// 목적: adjustment presentation preference를 UI 전용 설정으로 저장
// 입력: style: Classic 또는 Relative
// 출력: settings의 ui group이 갱신되고 sync됨
void EditorSettings::saveAdjustmentControlStyle(editor::AdjustmentControlStyle style) const
{
    m_settings.beginGroup(QStringLiteral("ui"));
    m_settings.setValue(QStringLiteral("adjustmentControlStyle"), static_cast<int>(style));
    m_settings.endGroup();
    m_settings.sync();
}

// 목적: 저장된 workspace presentation mode를 검증하여 복원
// 입력: 없음
// 출력: 저장값이 없거나 손상됐으면 Docked, 아니면 저장된 mode
WorkspaceLayoutMode EditorSettings::loadWorkspaceLayoutMode() const
{
    m_settings.beginGroup(QStringLiteral("ui"));
    bool converted = false;
    const int stored =
        m_settings.value(QStringLiteral("workspaceLayoutMode"), static_cast<int>(WorkspaceLayoutMode::Docked))
            .toInt(&converted);
    m_settings.endGroup();
    if (!converted || stored < static_cast<int>(WorkspaceLayoutMode::Docked) ||
        stored > static_cast<int>(WorkspaceLayoutMode::EdgeDrawer))
    {
        return WorkspaceLayoutMode::Docked;
    }
    return static_cast<WorkspaceLayoutMode>(stored);
}

// 목적: workspace presentation mode를 UI 전용 설정으로 저장
// 입력: mode: Docked 또는 EdgeDrawer
// 출력: settings의 ui group이 갱신되고 sync됨
void EditorSettings::saveWorkspaceLayoutMode(WorkspaceLayoutMode mode) const
{
    m_settings.beginGroup(QStringLiteral("ui"));
    m_settings.setValue(QStringLiteral("workspaceLayoutMode"), static_cast<int>(mode));
    m_settings.endGroup();
    m_settings.sync();
}

// 목적: drawer motion/effect 감소 preference 복원
// 입력: 없음
// 출력: animation/effect 감소를 요청하면 true
bool EditorSettings::loadReduceMotionAndEffects() const
{
    m_settings.beginGroup(QStringLiteral("ui"));
    const bool enabled = m_settings.value(QStringLiteral("reduceMotionAndEffects"), false).toBool();
    m_settings.endGroup();
    return enabled;
}

// 목적: drawer motion/effect 감소 preference 저장
// 입력: enabled: animation/effect 감소 여부
// 출력: settings의 ui group이 갱신되고 sync됨
void EditorSettings::saveReduceMotionAndEffects(bool enabled) const
{
    m_settings.beginGroup(QStringLiteral("ui"));
    m_settings.setValue(QStringLiteral("reduceMotionAndEffects"), enabled);
    m_settings.endGroup();
    m_settings.sync();
}

// 목적: 저장된 drawer terminal state와 panel 너비를 검증하여 복원
// 입력: 없음
// 출력: 저장값이 없거나 손상됐으면 안전한 기본 drawer state
DrawerWorkspaceState EditorSettings::loadDrawerWorkspaceState() const
{
    m_settings.beginGroup(QStringLiteral("ui/edgeDrawer"));
    DrawerWorkspaceState state;
    state.catalogOpen = m_settings.value(QStringLiteral("catalogOpen"), true).toBool();
    state.adjustmentsOpen = m_settings.value(QStringLiteral("adjustmentsOpen"), true).toBool();
    state.catalogWidth = loadDrawerWidth(m_settings, QStringLiteral("catalogWidth"), MaximumCatalogWidth);
    state.adjustmentsWidth = loadDrawerWidth(m_settings, QStringLiteral("adjustmentsWidth"), MaximumAdjustmentsWidth);
    bool converted = false;
    const int lastActive =
        m_settings.value(QStringLiteral("lastActive"), static_cast<int>(WorkspaceDrawer::Catalog)).toInt(&converted);
    m_settings.endGroup();
    if (converted && lastActive >= static_cast<int>(WorkspaceDrawer::Catalog) &&
        lastActive <= static_cast<int>(WorkspaceDrawer::Adjustments))
    {
        state.lastActive = static_cast<WorkspaceDrawer>(lastActive);
    }
    return state;
}

// 목적: drawer terminal state와 panel 너비를 UI 전용 설정으로 저장
// 입력: state: Open/Closed, 좌우 너비와 마지막 active drawer
// 출력: settings의 ui/edgeDrawer group이 갱신되고 sync됨
void EditorSettings::saveDrawerWorkspaceState(const DrawerWorkspaceState& state) const
{
    m_settings.beginGroup(QStringLiteral("ui/edgeDrawer"));
    m_settings.setValue(QStringLiteral("catalogOpen"), state.catalogOpen);
    m_settings.setValue(QStringLiteral("adjustmentsOpen"), state.adjustmentsOpen);
    m_settings.setValue(QStringLiteral("catalogWidth"),
                        std::clamp(state.catalogWidth, MinimumDrawerWidth, MaximumCatalogWidth));
    m_settings.setValue(QStringLiteral("adjustmentsWidth"),
                        std::clamp(state.adjustmentsWidth, MinimumDrawerWidth, MaximumAdjustmentsWidth));
    m_settings.setValue(QStringLiteral("lastActive"), static_cast<int>(state.lastActive));
    m_settings.endGroup();
    m_settings.sync();
}

}  // namespace flexraw::ui::settings
