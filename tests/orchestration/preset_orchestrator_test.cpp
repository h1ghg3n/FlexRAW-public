#include <optional>

#include <QDir>
#include <QTemporaryDir>

#include <gtest/gtest.h>

#include "catalog_orchestrator.h"
#include "preset_client.h"
#include "preset_orchestrator.h"

namespace flexraw::core::orchestration
{
namespace
{

class RecordingEditorClient final : public client::IEditorClient
{
public:
    // 목적: test가 구성한 현재 Editor snapshot 반환
    // 입력: 없음
    // 출력: selection, geometry와 adjustment 상태를 포함한 snapshot
    [[nodiscard]] client::EditorSnapshot editorSnapshot() const override
    {
        return snapshot;
    }

    // 목적: Preset test에서 사용하지 않는 source activation interface 충족
    // 입력: command: 미사용 activation command
    // 출력: 현재 snapshot
    [[nodiscard]] client::EditorResult activateSource(const client::ActivateEditorSourceCommand&) override
    {
        return client::EditorResult::success(snapshot);
    }

    // 목적: Preset test에서 사용하지 않는 Photo selection interface 충족
    // 입력: command: 미사용 selection command
    // 출력: 현재 snapshot
    [[nodiscard]] client::EditorResult selectPhoto(const client::SelectEditorPhotoCommand&) override
    {
        return client::EditorResult::success(snapshot);
    }

    // 목적: Preset test에서 사용하지 않는 selection clear interface 충족
    // 입력: 없음
    // 출력: selection을 제거한 snapshot
    [[nodiscard]] client::EditorResult clearEditorSelection() override
    {
        snapshot.hasSelection = false;
        return client::EditorResult::success(snapshot);
    }

    // 목적: Preset 적용이 Editor command를 정확히 한 번 호출하는지 기록
    // 입력: command: 적용할 전체 Develop parameter
    // 출력: parameter가 반영된 snapshot
    [[nodiscard]] client::EditorResult updateDevelopParams(const client::UpdateDevelopParamsCommand& command) override
    {
        ++updateCount;
        lastUpdate = command;
        snapshot.params = command.params;
        snapshot.canUndo = true;
        return client::EditorResult::success(snapshot);
    }

    // 목적: Preset test에서 사용하지 않는 Adjustment begin interface 충족
    // 입력: 없음
    // 출력: Adjustment가 활성화된 snapshot
    [[nodiscard]] client::EditorResult beginAdjustment() override
    {
        snapshot.adjustmentActive = true;
        return client::EditorResult::success(snapshot);
    }

    // 목적: Preset test에서 사용하지 않는 Adjustment end interface 충족
    // 입력: 없음
    // 출력: Adjustment가 종료된 snapshot
    [[nodiscard]] client::EditorResult endAdjustment() override
    {
        snapshot.adjustmentActive = false;
        return client::EditorResult::success(snapshot);
    }

    // 목적: Preset test에서 사용하지 않는 undo interface 충족
    // 입력: 없음
    // 출력: 현재 snapshot
    [[nodiscard]] client::EditorResult undoDevelop() override
    {
        return client::EditorResult::success(snapshot);
    }

    // 목적: Preset test에서 사용하지 않는 redo interface 충족
    // 입력: 없음
    // 출력: 현재 snapshot
    [[nodiscard]] client::EditorResult redoDevelop() override
    {
        return client::EditorResult::success(snapshot);
    }

    // 목적: Preset test에서 사용하지 않는 explicit save interface 충족
    // 입력: 없음
    // 출력: 현재 snapshot
    [[nodiscard]] client::EditorResult saveDevelopState() override
    {
        return client::EditorResult::success(snapshot);
    }

    client::EditorSnapshot snapshot;
    std::optional<client::UpdateDevelopParamsCommand> lastUpdate;
    int updateCount{0};
};

// 목적: 임시 Catalog를 열고 실패 시 test assertion으로 중단
// 입력: orchestrator: 열 Catalog owner, directory: lifetime 동안 유지할 temporary directory
// 출력: test assertion과 열린 Catalog session
void openTemporaryCatalog(CatalogOrchestrator& orchestrator, QTemporaryDir& directory)
{
    EXPECT_TRUE(directory.isValid());
    const QString path = QDir(directory.path()).filePath(QStringLiteral("preset.flexraw-catalog"));
    EXPECT_TRUE(orchestrator.openCatalog(path).hasValue());
}

TEST(PresetOrchestratorTest, SavesCurrentAdjustmentsWithoutPerPhotoGeometry)
{
    QTemporaryDir directory;
    CatalogOrchestrator catalog;
    openTemporaryCatalog(catalog, directory);
    RecordingEditorClient editor;
    editor.snapshot.hasSelection = true;
    editor.snapshot.params.exposureEv = 0.75F;
    editor.snapshot.params.hsl.channels[3] = {0.2F, -0.3F, 0.4F};
    editor.snapshot.params.rightAngleRotation = types::RightAngleRotation::Clockwise90;
    editor.snapshot.params.crop = {0.1, 0.2, 0.8, 0.9};
    PresetOrchestrator presets(catalog, editor);

    const client::PresetMutationResult saved = presets.saveCurrentPreset({"  Warm Portrait  ", "  Portraits  "});

    ASSERT_TRUE(saved.hasValue());
    EXPECT_GT(saved.value().presetId.value, 0);
    EXPECT_EQ(saved.value().name, "Warm Portrait");
    EXPECT_EQ(saved.value().category, "Portraits");
    EXPECT_EQ(saved.value().params.exposureEv, 0.75F);
    EXPECT_EQ(saved.value().params.hsl.channels[3], (types::HslChannelAdjustment{0.2F, -0.3F, 0.4F}));
    EXPECT_EQ(saved.value().params.rightAngleRotation, types::RightAngleRotation::None);
    EXPECT_EQ(saved.value().params.crop, types::NormalizedCrop{});

    const client::PresetListResult listed = presets.listPresets();
    ASSERT_TRUE(listed.hasValue());
    ASSERT_EQ(listed.value().size(), 1U);
    EXPECT_EQ(listed.value().front(), saved.value());
}

TEST(PresetOrchestratorTest, AppliesOneEditorUpdateWhilePreservingCurrentGeometry)
{
    QTemporaryDir directory;
    CatalogOrchestrator catalog;
    openTemporaryCatalog(catalog, directory);
    RecordingEditorClient editor;
    editor.snapshot.hasSelection = true;
    editor.snapshot.params.contrast = -0.4F;
    editor.snapshot.params.rightAngleRotation = types::RightAngleRotation::CounterClockwise90;
    editor.snapshot.params.crop = {0.15, 0.25, 0.85, 0.95};
    PresetOrchestrator presets(catalog, editor);

    const catalog::CatalogPresetStoreResult stored = catalog.savePreset(
        {QStringLiteral("Crisp"), QStringLiteral("Detail"), types::DevelopParams{.exposureEv = 0.5F}});
    ASSERT_TRUE(stored.hasValue());

    const client::EditorResult applied = presets.applyPreset({{stored.value()}});

    ASSERT_TRUE(applied.hasValue());
    ASSERT_TRUE(editor.lastUpdate.has_value());
    EXPECT_EQ(editor.updateCount, 1);
    EXPECT_EQ(editor.lastUpdate->params.exposureEv, 0.5F);
    EXPECT_EQ(editor.lastUpdate->params.contrast, 0.0F);
    EXPECT_EQ(editor.lastUpdate->params.rightAngleRotation, types::RightAngleRotation::CounterClockwise90);
    EXPECT_EQ(editor.lastUpdate->params.crop, (types::NormalizedCrop{0.15, 0.25, 0.85, 0.95}));
    EXPECT_TRUE(applied.value().canUndo);
}

TEST(PresetOrchestratorTest, RejectsPresetUseDuringActiveAdjustmentAndSupportsRemoval)
{
    QTemporaryDir directory;
    CatalogOrchestrator catalog;
    openTemporaryCatalog(catalog, directory);
    RecordingEditorClient editor;
    editor.snapshot.hasSelection = true;
    editor.snapshot.adjustmentActive = true;
    PresetOrchestrator presets(catalog, editor);

    const client::PresetMutationResult blockedSave = presets.saveCurrentPreset({"Blocked", ""});
    ASSERT_TRUE(blockedSave.hasError());
    EXPECT_EQ(blockedSave.error().code, client::ClientErrorCode::Conflict);

    editor.snapshot.adjustmentActive = false;
    const client::PresetMutationResult saved = presets.saveCurrentPreset({"Disposable", ""});
    ASSERT_TRUE(saved.hasValue());
    editor.snapshot.adjustmentActive = true;

    const client::EditorResult blockedApply = presets.applyPreset({saved.value().presetId});
    ASSERT_TRUE(blockedApply.hasError());
    EXPECT_EQ(blockedApply.error().code, client::ClientErrorCode::Conflict);
    EXPECT_EQ(editor.updateCount, 0);

    const client::PresetRemovalResult removed = presets.removePreset({saved.value().presetId});
    ASSERT_TRUE(removed.hasValue());
    EXPECT_EQ(removed.value().presetId, saved.value().presetId);
    ASSERT_TRUE(presets.listPresets().hasValue());
    EXPECT_TRUE(presets.listPresets().value().empty());
}

}  // namespace
}  // namespace flexraw::core::orchestration
