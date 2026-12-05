#pragma once

#include <string>
#include <utility>
#include <vector>

#include "preset_client.h"

namespace flexraw::ui::test_support
{

class EmptyPresetClient final : public core::client::IPresetClient
{
public:
    // 목적: preset과 무관한 MainWindow test에 빈 Catalog preset 목록 제공
    // 입력: 없음
    // 출력: 비어 있는 성공 목록
    [[nodiscard]] core::client::PresetListResult listPresets() const override
    {
        return core::client::PresetListResult::success({});
    }

    // 목적: preset 비대상 test의 예기치 않은 저장 command를 명시적 실패로 표시
    // 입력: command: 사용하지 않는 저장 command
    // 출력: test fixture 오용을 나타내는 InvalidArgument
    [[nodiscard]] core::client::PresetMutationResult saveCurrentPreset(
        const core::client::SaveCurrentPresetCommand&) override
    {
        return core::client::PresetMutationResult::failure(unexpectedCommandError("save"));
    }

    // 목적: preset 비대상 test의 예기치 않은 적용 command를 명시적 실패로 표시
    // 입력: command: 사용하지 않는 적용 command
    // 출력: test fixture 오용을 나타내는 InvalidArgument
    [[nodiscard]] core::client::EditorResult applyPreset(const core::client::ApplyPresetCommand&) override
    {
        return core::client::EditorResult::failure(unexpectedCommandError("apply"));
    }

    // 목적: preset 비대상 test의 예기치 않은 삭제 command를 명시적 실패로 표시
    // 입력: command: 사용하지 않는 삭제 command
    // 출력: test fixture 오용을 나타내는 InvalidArgument
    [[nodiscard]] core::client::PresetRemovalResult removePreset(const core::client::RemovePresetCommand&) override
    {
        return core::client::PresetRemovalResult::failure(unexpectedCommandError("remove"));
    }

private:
    // 목적: 예상하지 않은 Preset command의 deterministic test 오류 구성
    // 입력: operation: diagnostics에 기록할 command 이름
    // 출력: InvalidArgument category의 client error
    [[nodiscard]] static core::client::ClientError unexpectedCommandError(std::string operation)
    {
        return {core::client::ClientErrorCode::InvalidArgument,
                "Unexpected preset " + std::move(operation) + " command in unrelated UI test."};
    }
};

// 목적: preset과 무관한 MainWindow test가 공유할 stateless client 반환
// 입력: 없음
// 출력: process lifetime 동안 유효한 빈 Preset client 참조
[[nodiscard]] inline core::client::IPresetClient& emptyPresetClient()
{
    static EmptyPresetClient client;
    return client;
}

}  // namespace flexraw::ui::test_support
