#pragma once

#include "preset_client.h"

namespace flexraw::core::orchestration
{

class CatalogOrchestrator;

class PresetOrchestrator final : public client::IPresetClient
{
public:
    // 목적: Catalog preset persistence와 Editor operation을 하나의 Product use case로 연결
    // 입력: catalogOrchestrator: active Catalog authority, editorClient: current Editor authority
    // 출력: 두 dependency를 빌려 사용하는 PresetOrchestrator
    PresetOrchestrator(CatalogOrchestrator& catalogOrchestrator, client::IEditorClient& editorClient) noexcept;

    // 목적: active Catalog의 사용자 preset을 category와 이름 순서로 조회
    // 입력: 없음
    // 출력: geometry를 제외한 Develop parameter preset 목록 또는 session·database 오류
    [[nodiscard]] client::PresetListResult listPresets() const override;

    // 목적: 현재 Editor Develop 값을 geometry 제외 사용자 preset으로 저장
    // 입력: command: UTF-8 표시 이름과 category
    // 출력: 정규화되어 저장된 preset 또는 selection·validation·database 오류
    [[nodiscard]] client::PresetMutationResult saveCurrentPreset(
        const client::SaveCurrentPresetCommand& command) override;

    // 목적: 사용자 preset을 현재 Editor Photo에 하나의 Develop 변경으로 적용
    // 입력: command: active Catalog에서 조회할 preset identity
    // 출력: 현재 geometry를 보존한 Editor snapshot 또는 selection·history·database 오류
    [[nodiscard]] client::EditorResult applyPreset(const client::ApplyPresetCommand& command) override;

    // 목적: active Catalog에서 사용자 preset 하나를 삭제
    // 입력: command: 삭제할 preset identity
    // 출력: 삭제된 identity receipt 또는 validation·not-found·database 오류
    [[nodiscard]] client::PresetRemovalResult removePreset(const client::RemovePresetCommand& command) override;

private:
    CatalogOrchestrator& m_catalogOrchestrator;
    client::IEditorClient& m_editorClient;
};

}  // namespace flexraw::core::orchestration
