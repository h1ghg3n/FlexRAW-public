#pragma once

#include <cstdint>
#include <optional>
#include <string>

#include "catalog_photo_client.h"
#include "client_error.h"
#include "client_identity.h"
#include "client_result.h"
#include "editor_recipe_types.h"
#include "hsl_params.h"
#include "normalized_crop.h"
#include "right_angle_rotation.h"

namespace flexraw::core::client
{

enum class EditorWhiteBalanceMode : std::uint8_t
{
    AsShot,
    Custom,
};

enum class EditorPersistenceMode : std::uint8_t
{
    ExplicitOnly,
    AutoSave,
};

enum class EditorPersistenceState : std::uint8_t
{
    Clean,
    Pending,
    Failed,
};

struct EditorDevelopParams
{
    float exposureEv{0.0F};
    float contrast{0.0F};
    float highlights{0.0F};
    float shadows{0.0F};
    float whites{0.0F};
    float blacks{0.0F};
    float saturation{0.0F};
    float vibrance{0.0F};
    types::HslParams hsl;
    EditorWhiteBalanceMode whiteBalanceMode{EditorWhiteBalanceMode::AsShot};
    float whiteBalanceTemperatureKelvin{6500.0F};
    float whiteBalanceTint{0.0F};
    float clarity{0.0F};
    float dehaze{0.0F};
    float sharpeningAmount{0.0F};
    float sharpeningRadius{1.0F};
    float sharpeningDetail{0.0F};
    float sharpeningMasking{0.0F};
    float luminanceNoiseReduction{0.0F};
    float colorNoiseReduction{0.0F};
    float toneCurveShadows{0.0F};
    float toneCurveDarks{0.0F};
    float toneCurveLights{0.0F};
    float toneCurveHighlights{0.0F};
    float pointCurveBlack{0.0F};
    float pointCurveShadows{0.0F};
    float pointCurveMidtones{0.0F};
    float pointCurveHighlights{0.0F};
    float pointCurveWhite{0.0F};
    types::RightAngleRotation rightAngleRotation{types::RightAngleRotation::None};
    types::NormalizedCrop crop;

    bool operator==(const EditorDevelopParams&) const = default;
};

struct EditorSourceSnapshot
{
    std::string path;
    std::string extension;
    std::string displayName;
    CatalogFileKind kind{CatalogFileKind::Unknown};

    bool operator==(const EditorSourceSnapshot&) const = default;
};

struct EditorSourceResolutionCapabilities
{
    bool canAcceptReplacement{false};
    bool canRegisterReplacementAsNew{false};
    bool canRelinkSource{false};

    bool operator==(const EditorSourceResolutionCapabilities&) const = default;
};

struct EditorSnapshot
{
    bool hasSelection{false};
    ClientPhotoId photoId;
    SessionDevelopRevision developRevision;
    PersistedDevelopRevision persistedRevision;
    std::optional<EditorSourceSnapshot> source;
    EditorDevelopParams params;
    bool sourceProcessingAllowed{false};
    std::optional<CatalogSourceState> sourceState;
    EditorSourceResolutionCapabilities sourceResolution;
    bool dirty{false};
    bool adjustmentActive{false};
    bool canUndo{false};
    bool canRedo{false};
    EditorPersistenceMode persistenceMode{EditorPersistenceMode::ExplicitOnly};
    EditorPersistenceState persistenceState{EditorPersistenceState::Clean};
    std::optional<ClientError> persistenceError;

    types::LocalMaskDocument sourceFixedLocalMasks;
    EditorContentRevision contentRevision;
    std::optional<EditorMaskProjection> maskProjection;
    std::optional<LocalMaskDraftSnapshot> localMaskDraft;
    // canUndo/canRedo와 dirty/persistedRevision은 전체 recipe입니다. Legacy mutation은 local top을 건너뛰지 않습니다.
    bool legacyUndoSupported{false};
    bool legacyRedoSupported{false};
    bool anyEditActive{false};
    bool localMaskMutationAvailable{false};
    std::optional<ClientError> recipeProcessingError;

    bool operator==(const EditorSnapshot&) const = default;
};

struct SelectEditorPhotoCommand
{
    ClientPhotoId photoId;
};

struct ActivateEditorSourceCommand
{
    std::string sourceLocator;
    std::string extension;
    std::string displayName;
    CatalogFileKind kind{CatalogFileKind::Unknown};
};

struct UpdateDevelopParamsCommand
{
    EditorDevelopParams params;
};

using EditorResult = ClientResult<EditorSnapshot, ClientError>;

class IEditorClient
{
public:
    // 목적: implementation별 resource를 올바른 concrete destructor로 정리
    // 입력: 없음
    // 출력: 없음
    virtual ~IEditorClient() = default;

    // 목적: 현재 Editor session의 immutable Qt-free state 조회
    // 입력: 없음
    // 출력: selection, Develop state, source capability와 history snapshot
    [[nodiscard]] virtual EditorSnapshot editorSnapshot() const = 0;

    // 목적: Folder scan source를 active Catalog에 등록·resolve하고 Editor session으로 선택
    // 입력: command: normalized absolute UTF-8 source와 표시 metadata
    // 출력: stable Photo identity가 발급된 snapshot 또는 validation·Catalog 오류
    [[nodiscard]] virtual EditorResult activateSource(const ActivateEditorSourceCommand& command) = 0;

    // 목적: active Catalog의 stable PhotoId를 현재 Editor session으로 선택
    // 입력: command: 선택할 fixed-width Photo identity
    // 출력: 선택 후 snapshot 또는 validation·Catalog·Develop load 오류
    [[nodiscard]] virtual EditorResult selectPhoto(const SelectEditorPhotoCommand& command) = 0;

    // 목적: 현재 Editor selection과 해당 Photo의 session-local Develop state를 폐기
    // 입력: 없음
    // 출력: 다른 Photo history와 persisted data를 유지한 선택되지 않은 snapshot
    [[nodiscard]] virtual EditorResult clearEditorSelection() = 0;

    // 목적: 현재 Photo의 Develop parameter를 검증하고 session state에 반영
    // 입력: command: Qt-free Develop parameter 전체 값
    // 출력: 변경 후 snapshot 또는 selection·source·validation 오류
    [[nodiscard]] virtual EditorResult updateDevelopParams(const UpdateDevelopParamsCommand& command) = 0;

    // 목적: 연속 Develop parameter 조작을 하나의 undo 단위로 시작
    // 입력: 없음
    // 출력: Adjustment가 활성화된 snapshot 또는 현재 state 오류
    [[nodiscard]] virtual EditorResult beginAdjustment() = 0;

    // 목적: 현재 연속 Adjustment를 종료하고 undo 단위를 확정
    // 입력: 없음
    // 출력: Adjustment가 종료된 snapshot 또는 현재 state 오류
    [[nodiscard]] virtual EditorResult endAdjustment() = 0;

    // 목적: local document가 변하지 않는 aggregate history top을 legacy global surface에서 되돌림
    // 입력: 없음
    // 출력: 되돌린 snapshot 또는 selection·history 오류; local top은 UnsupportedFormat
    [[nodiscard]] virtual EditorResult undoDevelop() = 0;

    // 목적: local document가 변하지 않는 aggregate history top을 legacy global surface에서 재적용
    // 입력: 없음
    // 출력: 다시 적용한 snapshot 또는 selection·history 오류; local top은 UnsupportedFormat
    [[nodiscard]] virtual EditorResult redoDevelop() = 0;

    // 목적: global/local 전체 recipe를 같은 optimistic persisted revision으로 저장
    // 입력: 없음
    // 출력: 저장된 baseline과 revision snapshot 또는 conflict·database 오류
    [[nodiscard]] virtual EditorResult saveDevelopState() = 0;
};

}  // namespace flexraw::core::client
