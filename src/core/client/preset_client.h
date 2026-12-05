#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "client_error.h"
#include "client_result.h"
#include "editor_client.h"

namespace flexraw::core::client
{

struct ClientPresetId
{
    std::int64_t value{0};

    bool operator==(const ClientPresetId&) const = default;
};

struct PresetSnapshot
{
    ClientPresetId presetId;
    std::string name;
    std::string category;
    EditorDevelopParams params;
    std::int64_t createdAtMs{0};
    std::int64_t updatedAtMs{0};

    bool operator==(const PresetSnapshot&) const = default;
};

struct SaveCurrentPresetCommand
{
    std::string name;
    std::string category;
};

struct ApplyPresetCommand
{
    ClientPresetId presetId;
};

struct RemovePresetCommand
{
    ClientPresetId presetId;
};

struct PresetRemovalReceipt
{
    ClientPresetId presetId;

    bool operator==(const PresetRemovalReceipt&) const = default;
};

using PresetListResult = ClientResult<std::vector<PresetSnapshot>, ClientError>;
using PresetMutationResult = ClientResult<PresetSnapshot, ClientError>;
using PresetRemovalResult = ClientResult<PresetRemovalReceipt, ClientError>;

class IPresetClient
{
public:
    // 목적: implementation별 resource를 올바른 concrete destructor로 정리
    // 입력: 없음
    // 출력: 없음
    virtual ~IPresetClient() = default;

    // 목적: active Catalog의 사용자 preset을 category와 이름 순서로 조회
    // 입력: 없음
    // 출력: geometry를 제외한 Develop parameter preset 목록 또는 session·database 오류
    [[nodiscard]] virtual PresetListResult listPresets() const = 0;

    // 목적: 현재 Editor Develop 값을 geometry 제외 사용자 preset으로 저장
    // 입력: command: UTF-8 표시 이름과 category
    // 출력: 정규화되어 저장된 preset 또는 selection·validation·database 오류
    [[nodiscard]] virtual PresetMutationResult saveCurrentPreset(const SaveCurrentPresetCommand& command) = 0;

    // 목적: 사용자 preset을 현재 Editor Photo에 하나의 Develop 변경으로 적용
    // 입력: command: active Catalog에서 조회할 preset identity
    // 출력: 현재 geometry를 보존한 Editor snapshot 또는 selection·history·database 오류
    [[nodiscard]] virtual EditorResult applyPreset(const ApplyPresetCommand& command) = 0;

    // 목적: active Catalog에서 사용자 preset 하나를 삭제
    // 입력: command: 삭제할 preset identity
    // 출력: 삭제된 identity receipt 또는 validation·not-found·database 오류
    [[nodiscard]] virtual PresetRemovalResult removePreset(const RemovePresetCommand& command) = 0;
};

}  // namespace flexraw::core::client
