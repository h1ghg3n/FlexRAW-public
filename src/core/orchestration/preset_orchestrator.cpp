#include "preset_orchestrator.h"

#include <cstddef>
#include <optional>
#include <utility>

#include <QByteArray>
#include <QString>
#include <QStringDecoder>

#include "catalog_orchestrator.h"
#include "client_error_projection.h"
#include "editor_client_projection.h"
#include "preset.h"

namespace flexraw::core::orchestration
{
namespace
{

// 목적: Qt 내부 문자열을 byte length가 보존된 UTF-8 Product Contract 값으로 변환
// 입력: value: preset repository의 이름 또는 category
// 출력: UTF-8 std::string
[[nodiscard]] std::string toClientString(const QString& value)
{
    const QByteArray utf8 = value.toUtf8();
    return {utf8.constData(), static_cast<std::size_t>(utf8.size())};
}

// 목적: Product Contract 문자열을 invalid UTF-8을 허용하지 않는 Qt 내부 값으로 변환
// 입력: value: caller가 전달한 UTF-8 byte sequence
// 출력: 유효한 QString 또는 decoding 실패 시 빈 값
[[nodiscard]] std::optional<QString> decodeClientString(const std::string& value)
{
    QStringDecoder decoder(QStringDecoder::Utf8);
    const QString decoded = decoder.decode(QByteArray(value.data(), static_cast<qsizetype>(value.size())));
    return decoder.hasError() ? std::nullopt : std::optional<QString>{decoded};
}

// 목적: Preset에 포함하지 않는 per-photo geometry를 기본값으로 제거
// 입력: params: 현재 Editor의 전체 DevelopParams
// 출력: rotation과 crop이 기본값인 preset parameter
[[nodiscard]] types::DevelopParams withoutGeometry(types::DevelopParams params) noexcept
{
    params.rightAngleRotation = types::RightAngleRotation::None;
    params.crop = {};
    return params;
}

// 목적: Catalog preset record를 Qt-free Product Contract snapshot으로 투영
// 입력: preset: repository가 검증한 catalog-local preset
// 출력: fixed-width identity, UTF-8 metadata와 geometry 제외 neutral DevelopParams snapshot
[[nodiscard]] client::PresetSnapshot toClientPreset(const catalog::CatalogPreset& preset)
{
    return {
        {preset.id},
        toClientString(preset.definition.name),
        toClientString(preset.definition.category),
        toClientDevelopParams(withoutGeometry(preset.definition.params)),
        preset.createdAtMs,
        preset.updatedAtMs,
    };
}

// 목적: 저장된 preset adjustment에 현재 Photo geometry를 합성
// 입력: presetParams: geometry 제외 preset, currentParams: 현재 Editor parameter
// 출력: preset adjustment와 기존 rotation/crop을 함께 가진 적용 parameter
[[nodiscard]] types::DevelopParams withCurrentGeometry(types::DevelopParams presetParams,
                                                       const types::DevelopParams& currentParams) noexcept
{
    presetParams.rightAngleRotation = currentParams.rightAngleRotation;
    presetParams.crop = currentParams.crop;
    return presetParams;
}

// 목적: Preset command 전제 위반을 공통 InvalidArgument client error로 구성
// 입력: message: consumer 진단용 technical message
// 출력: 실패 상태의 Preset mutation result용 ClientError
[[nodiscard]] client::ClientError makeInvalidArgument(std::string message)
{
    return {client::ClientErrorCode::InvalidArgument, std::move(message)};
}

// 목적: Preset 적용 중 active Adjustment 충돌을 공통 client error로 구성
// 입력: 없음
// 출력: Conflict 분류의 technical error
[[nodiscard]] client::ClientError makeAdjustmentConflict()
{
    return {client::ClientErrorCode::Conflict, "The active Adjustment must finish before using a preset."};
}

}  // namespace

// 목적: Catalog preset persistence와 Editor operation을 하나의 Product use case로 연결
// 입력: catalogOrchestrator: active Catalog authority, editorClient: current Editor authority
// 출력: 두 dependency를 빌려 사용하는 PresetOrchestrator
PresetOrchestrator::PresetOrchestrator(CatalogOrchestrator& catalogOrchestrator,
                                       client::IEditorClient& editorClient) noexcept
    : m_catalogOrchestrator(catalogOrchestrator), m_editorClient(editorClient)
{}

// 목적: active Catalog의 사용자 preset을 category와 이름 순서로 조회
// 입력: 없음
// 출력: geometry를 제외한 Develop parameter preset 목록 또는 session·database 오류
client::PresetListResult PresetOrchestrator::listPresets() const
{
    const catalog::CatalogPresetListResult listed = m_catalogOrchestrator.listPresets();
    if (listed.hasError())
    {
        return client::PresetListResult::failure(toClientError(listed.error()));
    }

    std::vector<client::PresetSnapshot> presets;
    presets.reserve(static_cast<std::size_t>(listed.value().size()));
    for (const catalog::CatalogPreset& preset : listed.value())
    {
        presets.push_back(toClientPreset(preset));
    }
    return client::PresetListResult::success(std::move(presets));
}

// 목적: 현재 Editor Develop 값을 geometry 제외 사용자 preset으로 저장
// 입력: command: UTF-8 표시 이름과 category
// 출력: 정규화되어 저장된 preset 또는 selection·validation·database 오류
client::PresetMutationResult PresetOrchestrator::saveCurrentPreset(const client::SaveCurrentPresetCommand& command)
{
    const std::optional<QString> name = decodeClientString(command.name);
    const std::optional<QString> category = decodeClientString(command.category);
    if (!name.has_value() || !category.has_value())
    {
        return client::PresetMutationResult::failure(makeInvalidArgument("Preset metadata must be valid UTF-8."));
    }

    const client::EditorSnapshot editor = m_editorClient.editorSnapshot();
    if (!editor.hasSelection)
    {
        return client::PresetMutationResult::failure(makeInvalidArgument("No Editor photo is selected."));
    }
    if (editor.adjustmentActive)
    {
        return client::PresetMutationResult::failure(makeAdjustmentConflict());
    }

    const preset::PresetDefinition definition{
        *name,
        *category,
        withoutGeometry(fromClientDevelopParams(editor.params)),
    };
    const catalog::CatalogPresetStoreResult saved = m_catalogOrchestrator.savePreset(definition);
    if (saved.hasError())
    {
        return client::PresetMutationResult::failure(toClientError(saved.error()));
    }

    const catalog::CatalogPresetLoadResult loaded = m_catalogOrchestrator.loadPreset(saved.value());
    return loaded.hasError() ? client::PresetMutationResult::failure(toClientError(loaded.error()))
                             : client::PresetMutationResult::success(toClientPreset(loaded.value()));
}

// 목적: 사용자 preset을 현재 Editor Photo에 하나의 Develop 변경으로 적용
// 입력: command: active Catalog에서 조회할 preset identity
// 출력: 현재 geometry를 보존한 Editor snapshot 또는 selection·history·database 오류
client::EditorResult PresetOrchestrator::applyPreset(const client::ApplyPresetCommand& command)
{
    const client::EditorSnapshot editor = m_editorClient.editorSnapshot();
    if (!editor.hasSelection)
    {
        return client::EditorResult::failure(makeInvalidArgument("No Editor photo is selected."));
    }
    if (editor.adjustmentActive)
    {
        return client::EditorResult::failure(makeAdjustmentConflict());
    }

    const catalog::CatalogPresetLoadResult loaded = m_catalogOrchestrator.loadPreset(command.presetId.value);
    if (loaded.hasError())
    {
        return client::EditorResult::failure(toClientError(loaded.error()));
    }

    const types::DevelopParams currentParams = fromClientDevelopParams(editor.params);
    const types::DevelopParams appliedParams = withCurrentGeometry(loaded.value().definition.params, currentParams);
    return m_editorClient.updateDevelopParams({toClientDevelopParams(appliedParams)});
}

// 목적: active Catalog에서 사용자 preset 하나를 삭제
// 입력: command: 삭제할 preset identity
// 출력: 삭제된 identity receipt 또는 validation·not-found·database 오류
client::PresetRemovalResult PresetOrchestrator::removePreset(const client::RemovePresetCommand& command)
{
    const catalog::CatalogPresetRemoveResult removed = m_catalogOrchestrator.removePreset(command.presetId.value);
    return removed.hasError() ? client::PresetRemovalResult::failure(toClientError(removed.error()))
                              : client::PresetRemovalResult::success(client::PresetRemovalReceipt{command.presetId});
}

}  // namespace flexraw::core::orchestration
