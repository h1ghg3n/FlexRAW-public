#pragma once

#include <memory>
#include <optional>

#include <QHash>
#include <QMainWindow>
#include <QString>

#include "activity_client.h"
#include "catalog_culling_client.h"
#include "catalog_entry.h"
#include "catalog_folder_client.h"
#include "catalog_inclusion_client.h"
#include "catalog_photo_client.h"
#include "catalog_project.h"
#include "catalog_project_client.h"
#include "catalog_session_client.h"
#include "catalog_startup_settings_client.h"
#include "catalog_thumbnail_client.h"
#include "develop_params.h"
#include "editor_client.h"
#include "editor_event_client.h"
#include "editor_recipe_client.h"
#include "export_client.h"
#include "export_defaults_client.h"
#include "folder_import_client.h"
#include "preset_client.h"
#include "preview_presentation_client.h"
#include "qt_display_presentation_adapter.h"
#include "source_resolution_client.h"
#include "worker_health_client.h"
#include "worker_profile_client.h"

namespace flexraw::ui::catalog
{
class CatalogListWidget;
class SourceResolutionWidget;
}  // namespace flexraw::ui::catalog

namespace flexraw::ui::editor
{
class DevelopPanel;
class PresetPanel;
class PreviewWidget;
class LocalMaskPanel;
class LocalMaskOverlay;
class LocalMaskController;
}  // namespace flexraw::ui::editor

namespace flexraw::ui::console
{
class ConsoleModeWidget;
}

namespace flexraw::core::orchestration
{
struct EditorState;
}  // namespace flexraw::core::orchestration

namespace flexraw::platform
{
class IDisplayProfileService;
}

namespace flexraw::core::client
{
class IRuntimeResourceSettingsClient;
}

class QScreen;
class QShowEvent;

namespace flexraw::ui::facade
{
class CatalogEditorFacade;
}

namespace flexraw::ui::mainwindow
{
class EdgeDrawerWorkspace;
class QtActivityAdapter;
}  // namespace flexraw::ui::mainwindow

class QAction;
class QCloseEvent;
class QComboBox;
class QLabel;
class QProgressBar;
class QSettings;
class QStackedWidget;
class QTimer;
class QToolButton;
class QWidget;

namespace flexraw::ui::mainwindow
{

enum class CatalogStartupNoticeKind
{
    None,
    CatalogOpened,
    RecoveredWithManagedCatalog,
    StartupCatalogUnavailable,
};

struct CatalogStartupNotice
{
    CatalogStartupNoticeKind kind{CatalogStartupNoticeKind::None};
    QString requestedCatalogPath;
};

class MainWindow : public QMainWindow
{
public:
    // 목적: Flexraw 첫 catalog-to-preview window를 editor session adapter로 초기화
    // 입력: catalogEditorFacade: GUI와 Folder lifecycle boundary, presetClient: Catalog preset use case,
    //       Export command/event/default contract, applicationSettings/profile client, optional Worker health와
    //       Catalog startup notice/settings와 display profile/resolver capability, parent: Qt 부모 widget
    //       previewEventSource: 같은 Editor authority의 caller-owned source; window/subscription보다 오래 유지
    //       resourceSettingsClient: optional borrowed Runtime 설정; window와 modal dialog보다 오래 유지
    // 출력: 초기화된 MainWindow 객체
    explicit MainWindow(facade::CatalogEditorFacade& catalogEditorFacade,
                        core::client::IPresetClient& presetClient,
                        core::client::IExportClient& exportClient,
                        core::client::IExportEventSource& exportEventSource,
                        core::client::IExportDefaultsClient& exportDefaultsClient,
                        QSettings& applicationSettings,
                        core::client::IWorkerProfileClient& workerProfileClient,
                        CatalogStartupNotice catalogStartupNotice = {},
                        core::client::IWorkerHealthClient* workerHealthClient = nullptr,
                        core::client::IWorkerHealthEventSource* workerHealthEventSource = nullptr,
                        core::client::ICatalogStartupSettingsClient* catalogStartupSettingsClient = nullptr,
                        platform::IDisplayProfileService* displayProfileService = nullptr,
                        facade::DisplayTargetResolver displayTargetResolver = {},
                        QWidget* parent = nullptr,
                        core::client::IPreviewPresentationEventSource* previewEventSource = nullptr,
                        core::client::IEditorRecipeClient* editorRecipeClient = nullptr,
                        core::client::IPreviewEditableSourceClient* previewEditableSourceClient = nullptr,
                        core::client::IRuntimeResourceSettingsClient* resourceSettingsClient = nullptr);
    // 목적: controller를 borrowed widgets와 display cache보다 먼저 정리
    // 입력: 없음
    // 출력: outliving Runtime client lifetime 보존
    ~MainWindow() override;

protected:
    // 목적: explicit save policy에서 dirty catalog edit의 종료 전 저장 여부 확인
    // 입력: event: Qt window close event
    // 출력: 저장·폐기 선택 시 종료, 취소·저장 실패 시 종료 중단
    void closeEvent(QCloseEvent* event) override;

    // 목적: native top-level window 생성 뒤 current QScreen 관찰과 첫 ICC presentation target 설정
    // 입력: event: Qt show lifecycle event
    // 출력: screenChanged 연결과 retained Preview frame의 current monitor 재투영
    void showEvent(QShowEvent* event) override;

private:
    // 목적: optional Mask leaf와 presentation owner 연결
    // 입력: 없음
    // 출력: capability 없으면 기존 UI 유지
    void initializeLocalMasks();
    // 목적: 사용자 Mask entry/exit 조립
    // 입력: enabled: action 선택
    // 출력: 성공한 attachment만 활성 표시
    void setLocalMaskEditingEnabled(bool enabled);
    // 목적: 승인된 전환 전에 own draft를 확정하고 Tool 해제
    // 입력: 없음
    // 출력: 외부 draft/실패면 false
    bool finishLocalMasks();
    // 목적: 명시 Save/source/Undo의 active draft guard
    // 입력: 없음
    // 출력: draft가 없으면 true
    bool requireNoLocalDraft();
    // 목적: host ownership 변경 후 matching Normal 복귀
    // 입력: active/token: controller가 받은 값
    // 출력: stale cache를 표시하지 않는 role 전환
    void localMaskOwnershipChanged(bool active, core::client::PreviewSourceBindingToken token);
    // 목적: 전체 neutral snapshot을 UI에 반영
    // 입력: snapshot: authoritative owner 값
    // 출력: echo 없는 global/history/action 표시
    void presentEditorSnapshot(const core::client::EditorSnapshot& snapshot);
    // 목적: status bar의 compact Activity label, indeterminate progress와 cancel control 구성
    // 입력: 없음
    // 출력: 초기에는 숨겨진 Activity presentation widget 생성
    void initializeActivityStatus();

    // 목적: Managed Catalog startup open, 복구 또는 실패 결과를 비차단 사용자 안내로 표시
    // 입력: 없음
    // 출력: 정상 open 상태 표시 또는 복구·실패 warning dialog 생성
    void presentCatalogStartupNotice();

    // 목적: Qt-free Activity client를 실제 MainWindow presentation consumer에 연결
    // 입력: 없음
    // 출력: RAII subscription 보관 또는 구조화된 오류 logging
    void subscribeToActivityEvents();

    // 목적: Qt-free Folder operation event source를 MainWindow presentation에 연결
    // 입력: 없음
    // 출력: RAII subscription 보관 또는 구조화된 오류 logging
    void subscribeToFolderOperationEvents();

    // 목적: Qt-free Preview presentation event source를 MainWindow view에 연결
    // 입력: 없음
    // 출력: RAII subscription 보관 또는 구조화된 오류 logging
    void subscribeToPreviewPresentationEvents();

    // 목적: QWindow current screen의 ICC target으로 retained Preview presentation 갱신
    // 입력: screen: Qt backend가 선택한 current screen
    // 출력: target이 바뀌면 Current/Before frame을 RAW 재처리 없이 다시 표시
    void updateDisplayPresentationTarget(QScreen* screen);

    // 목적: Qt-free Catalog thumbnail event source를 MainWindow view에 연결
    // 입력: 없음
    // 출력: RAII subscription 보관 또는 구조화된 오류 logging
    void subscribeToCatalogThumbnailEvents();

    // 목적: Qt-free Source Resolution event source를 MainWindow presentation에 연결
    // 입력: 없음
    // 출력: RAII subscription 보관 또는 구조화된 오류 logging
    void subscribeToSourceResolutionEvents();

    // 목적: active Catalog의 사용자 preset 목록을 panel state와 동기화
    // 입력: preferredPresetId: 저장·갱신 뒤 유지할 optional preset identity
    // 출력: 목록 조회와 presentation 갱신에 성공했으면 true
    bool refreshPresets(std::optional<core::client::ClientPresetId> preferredPresetId = std::nullopt);

    // 목적: 현재 Editor 보정값을 geometry 제외 사용자 preset으로 저장
    // 입력: name: 표시 이름, category: optional 분류 이름
    // 출력: 저장 결과와 갱신된 목록을 panel/status에 반영
    void saveCurrentPreset(const QString& name, const QString& category);

    // 목적: 선택한 Catalog preset을 현재 Editor Photo에 적용
    // 입력: presetId: Catalog-scoped preset identity
    // 출력: Editor projection과 Preview lifecycle 갱신
    void applyPreset(qint64 presetId);

    // 목적: 사용자 확인 뒤 선택한 Catalog preset을 삭제
    // 입력: presetId: Catalog-scoped identity, label: confirmation용 표시 text
    // 출력: 삭제 성공 시 목록 갱신
    void removePreset(qint64 presetId, const QString& label);

    // 목적: Preset typed error를 localized 사용자 문구와 diagnostics log로 분리
    // 입력: error: frontend-neutral code와 technical diagnostics
    // 출력: technical detail 없는 status 표시와 stale 목록 보정
    void presentPresetError(const core::client::ClientError& error);

    // 목적: Preset typed error code를 localized 사용자 안내로 변환
    // 입력: code: frontend-neutral common error category
    // 출력: technical detail이 포함되지 않은 상태 문구
    [[nodiscard]] QString presetFailureMessage(core::client::ClientErrorCode code) const;

    // 목적: immutable Preview snapshot/event를 image·analysis·status presentation에 반영
    // 입력: event: initial state, frame update, warning 또는 terminal
    // 출력: PreviewWidget과 DevelopPanel 표시 갱신
    void handlePreviewPresentationEvent(const core::client::PreviewPresentationEvent& event);

    // 목적: 비교 snapshot과 warning/terminal을 After frame과 독립적으로 표시
    // 입력: event: immutable 비교 transition 또는 초기 snapshot
    // 출력: 비교 frame·action 상태 갱신
    void handlePreviewComparisonEvent(const core::client::PreviewPresentationEvent& event);

    // 목적: crop-edit snapshot과 lifecycle을 full-frame overlay presentation에 반영
    // 입력: event: immutable crop editing snapshot/transition
    // 출력: crop action, display slot과 PreviewWidget transient state 갱신
    void handlePreviewCropEditingEvent(const core::client::PreviewPresentationEvent& event);

    // 목적: bounded source-detail snapshot과 lifecycle을 current Preview camera에 투영
    // 입력: event: immutable detail transition 또는 initial snapshot
    // 출력: retained detail frame, fallback 상태와 diagnostics 갱신
    void handlePreviewDetailEvent(const core::client::PreviewPresentationEvent& event);

    // 목적: PreviewWidget camera가 계산한 visible source region을 Product command로 전달
    // 입력: sourceFrameRequestId: current Final identity, region: bounded crop-local source 범위
    // 출력: accepted detail lifecycle 시작 또는 Standard fallback 안내
    void requestPreviewDetail(core::client::PreviewRequestId sourceFrameRequestId,
                              const core::client::PreviewSourceRegion& region);

    // 목적: source projection 종료를 authoritative detail command 해제로 전달
    // 입력: 없음
    // 출력: retained detail slot과 Product detail lifecycle 해제
    void clearPreviewDetail();

    // 목적: 활성 Normal/Crop의 accepted Final parent를 source camera에 연결
    // 입력: 없음
    // 출력: exact 또는 legacy reference와 100% action 갱신
    void updatePreviewSourceReference();

    // 목적: 검증된 Normal frame의 pixels·analysis·Final reference 표시
    // 입력: frame: 현재 identity의 frame snapshot
    // 출력: camera basis와 raster-local clipping에 맞는 presentation
    void presentNormalPreview(const core::client::PreviewFrameSnapshot& frame);

    // 목적: Before·Split GUI mode를 Core 비교 command와 동기화
    // 입력: split: 분할 표시 여부, enabled: 선택한 action의 활성 상태
    // 출력: 비교 요청 또는 After 표시 복귀
    void setPreviewComparisonMode(bool split, bool enabled);

    // 목적: Crop action 상태를 Core full-frame source command와 동기화
    // 입력: enabled: crop tool 활성화 여부
    // 출력: accepted source를 기다리거나 일반 Preview로 복귀
    void setCropEditingEnabled(bool enabled);

    // 목적: GUI-owned crop draft를 기존 adjustment transaction으로 한 번 commit
    // 입력: crop: orientation 적용 full-frame 기준 normalized rectangle
    // 출력: whole-recipe update와 one-step undo history가 성공했으면 true
    [[nodiscard]] bool commitCropGesture(const core::types::NormalizedCrop& crop);

    // 목적: 현재 crop draft를 commit하고 crop editing session 종료
    // 입력: 없음
    // 출력: commit 또는 no-op 성공 시 session 종료
    void applyCropEditing();

    // 목적: 현재 crop draft를 폐기하고 committed Crop을 유지한 채 session 종료
    // 입력: 없음
    // 출력: Product crop 변경 없이 crop source 해제
    void cancelCropEditing();

    // 목적: 선택적으로 current draft를 commit한 뒤 crop source와 presentation 종료
    // 입력: commitDraft: true이면 session 종료 전에 current draft commit
    // 출력: 요청한 commit과 source 해제가 모두 성공하면 true
    [[nodiscard]] bool finishCropEditing(bool commitDraft);

    // 목적: Core invalidation 뒤 GUI-owned crop presentation만 폐기
    // 입력: 없음
    // 출력: action, controls, retained frame과 PreviewWidget state 초기화
    void clearCropEditingPresentation();

    // 목적: 현재 committed crop을 full-frame identity로 reset
    // 입력: 없음
    // 출력: 기존 adjustment transaction으로 reset commit
    void resetCrop();

    // 목적: 현재 rotation과 committed crop을 한 recipe로 합성해 90도 회전
    // 입력: delta: clockwise 또는 counterclockwise right-angle rotation
    // 출력: 기존 adjustment transaction의 one-step history로 전체 recipe 갱신
    void rotateCurrentPhoto(core::types::RightAngleRotation delta);

    // 목적: immutable Catalog thumbnail frame/issue/terminal을 list presentation에 반영
    // 입력: event: initial state 또는 window lifecycle transition
    // 출력: current generation row icon/terminal 상태 갱신
    void handleCatalogThumbnailEvent(const core::client::CatalogThumbnailEvent& event);

    // 목적: initial/active/terminal Folder lifecycle을 MainWindow 상태로 투영
    // 입력: event: immutable Folder operation event
    // 출력: action enablement와 scan/import presentation 갱신
    void handleFolderOperationEvent(const core::client::FolderOperationEvent& event);

    // 목적: accepted Folder scan/import 시작 상태를 action과 preview presentation에 반영
    // 입력: receipt: operation kind와 normalized folder path
    // 출력: 중복 command 차단과 scan 종류별 status 표시
    void handleFolderOperationStarted(const core::client::FolderOperationReceipt& receipt);

    // 목적: Folder scan/import exact terminal을 list 또는 Catalog navigation에 적용
    // 입력: terminal: completion snapshot 또는 구조화된 실패
    // 출력: action 복원과 scan/import 결과 표시
    void handleFolderOperationTerminal(const core::client::FolderOperationTerminal& terminal);

    // 목적: immutable active 목록을 status bar progress와 owner cancel target에 투영
    // 입력: event: initial 또는 lifecycle transition 뒤 Activity snapshot
    // 출력: active 여부와 cancellability에 맞는 compact status UI
    void updateActivityUi(const core::client::ActivityEvent& event);

    // 목적: status bar에 선택된 cancellable Activity를 실제 owner에서 취소
    // 입력: 없음
    // 출력: cancellation command 전달 또는 non-modal 실패 안내
    void cancelDisplayedActivity();

    // 목적: 새 catalog file 경로를 선택하고 migration된 빈 catalog 생성
    // 입력: 없음
    // 출력: 없음
    void createCatalog();

    // 목적: catalog file 선택 dialog를 열고 stable PhotoId 목록을 현재 window에 연결
    // 입력: 없음
    // 출력: 없음
    void openCatalog();

    // 목적: active Catalog를 닫고 Catalog·Editor presentation을 비활성 상태로 초기화
    // 입력: 없음
    // 출력: 없음
    void closeCatalog();

    // 목적: 지정 catalog를 단일 active session으로 열고 stable PhotoId 목록 표시
    // 입력: catalogPath: 생성하거나 열 catalog file 경로, openMode: explicit create/open 의도
    // 출력: catalog와 photo list를 모두 열었으면 true
    [[nodiscard]] bool openCatalogPath(const QString& catalogPath, core::client::CatalogOpenMode openMode);

    // 목적: 이미 열린 Catalog의 photo 목록과 관련 action을 현재 window에 반영
    // 입력: 없음
    // 출력: photo 목록을 정상 조회해 표시했으면 true
    [[nodiscard]] bool refreshCatalogPhotos();

    // 목적: active Catalog의 distinct Folder scope를 navigation control에 반영
    // 입력: 없음
    // 출력: Folder summary 조회와 control 갱신에 성공하면 true
    [[nodiscard]] bool refreshCatalogFolders();

    // 목적: active Catalog Project 목록을 navigation control에 반영
    // 입력: preferredProjectId: refresh 뒤 유지할 optional Project identity
    // 출력: Project 조회와 control 갱신에 성공하면 true
    [[nodiscard]] bool refreshCatalogProjects(
        std::optional<core::catalog::ProjectId> preferredProjectId = std::nullopt);

    // 목적: 사용자가 선택한 전체 Catalog 또는 exact Folder scope로 photo page 전환
    // 입력: index: Folder scope combo box의 선택 index
    // 출력: active adjustment와 dirty state 정리 후 선택 scope의 첫 page 표시
    void changeCatalogFolderScope(int index);

    // 목적: 사용자가 선택한 Catalog/Folder 또는 Project scope로 photo page 전환
    // 입력: index: Project scope combo box의 선택 index
    // 출력: active adjustment와 dirty state 정리 후 선택 scope의 첫 page 표시
    void changeCatalogProjectScope(int index);

    // 목적: 이름 입력을 받아 active Catalog에 Project 생성
    // 입력: 없음
    // 출력: 생성 성공 시 새 Project scope로 이동
    void createProject();

    // 목적: 현재 Project의 표시 이름 변경
    // 입력: 없음
    // 출력: 변경 성공 시 Project navigation 갱신
    void renameCurrentProject();

    // 목적: 현재 Project와 membership 삭제
    // 입력: 없음
    // 출력: 사용자 확인 후 Photo를 보존하고 Catalog scope로 이동
    void removeCurrentProject();

    // 목적: 현재 multi-selection Photo를 사용자가 고른 Project에 추가
    // 입력: 없음
    // 출력: photo별 idempotent membership command 결과를 status에 표시
    void addSelectedPhotosToProject();

    // 목적: 현재 multi-selection Photo를 active Project에서 제거
    // 입력: 없음
    // 출력: membership 제거 후 active Project 첫 page reload
    void removeSelectedPhotosFromProject();

    // 목적: Catalog session, active Project와 selected Photo에 맞춰 Project action 상태 갱신
    // 입력: 없음
    // 출력: 유효한 Project command만 활성화
    void updateProjectActions();

    // 목적: 선택된 Catalog Photo batch에 persisted Pick·Reject·Neutral 상태 적용
    // 입력: state: 선택 Photo 전체에 적용할 target culling state
    // 출력: mutation receipt 뒤 같은 scope/filter page와 selection presentation 갱신
    void setSelectedPhotoCulling(core::client::CatalogCullingState state);

    // 목적: 사용자가 선택한 선별 filter로 현재 Catalog/Folder/Project 첫 page 전환
    // 입력: index: culling filter combo box index
    // 출력: dirty state 저장 후 All·Pick·Reject filter 적용
    void changeCatalogCullingFilter(int index);

    // 목적: Catalog page와 selection availability에 맞춰 선별 controls 활성화 갱신
    // 입력: 없음
    // 출력: filter와 mutation action이 유효한 context에서만 활성화
    void updateCatalogCullingActions();

    // 목적: 선택된 Catalog Photo batch에 persisted 포함·제외 상태 적용
    // 입력: state: 선택 Photo 전체에 적용할 target inclusion state
    // 출력: mutation receipt 뒤 같은 scope/filter page와 selection presentation 갱신
    void setSelectedPhotoInclusion(core::client::CatalogInclusionState state);

    // 목적: 사용자가 선택한 등록 포함 filter로 현재 Catalog/Folder/Project 첫 page 전환
    // 입력: index: inclusion filter combo box index
    // 출력: dirty state 저장 후 Included·Excluded filter 적용
    void changeCatalogInclusionFilter(int index);

    // 목적: Catalog page와 selection availability에 맞춰 등록 포함 controls 활성화 갱신
    // 입력: 없음
    // 출력: 현재 view에서 유효한 제외 또는 복원 action만 활성화
    void updateCatalogInclusionActions();

    // 목적: cursor 요청에 해당하는 bounded Catalog photo page를 현재 목록에 적용
    // 입력: request: page 크기, 이동 방향과 exclusive cursor
    // 출력: 조회와 UI 적용에 성공하면 true
    [[nodiscard]] bool loadCatalogPhotoPage(const core::client::CatalogPhotoPageRequest& request);

    // 목적: 현재 첫 record 이전의 Catalog photo page로 이동
    // 입력: 없음
    // 출력: dirty state 저장 후 이전 page 적용
    void showPreviousCatalogPage();

    // 목적: 현재 마지막 record 다음의 Catalog photo page로 이동
    // 입력: 없음
    // 출력: dirty state 저장 후 다음 page 적용
    void showNextCatalogPage();

    // 목적: Catalog page cursor state와 navigation control 초기화
    // 입력: 없음
    // 출력: 현재 page가 제거되고 navigation button 비활성화
    void resetCatalogPhotoPage();

    // 목적: 현재 page의 이전·다음 cursor 존재 여부를 button 상태에 반영
    // 입력: 없음
    // 출력: 유효한 방향의 navigation button만 활성화
    void updateCatalogPageActions();

    // 목적: 현재 열린 catalog에 추가할 photo folder를 선택하고 background scan 시작
    // 입력: 없음
    // 출력: 없음
    void importFolder();

    // 목적: 현재 Catalog snapshot을 baseline으로 Folder import command 제출
    // 입력: folderPath: file dialog에서 선택한 folder
    // 출력: accepted lifecycle 또는 non-modal submission 실패 표시
    void submitFolderImport(const QString& folderPath);

    // 목적: folder 선택 dialog를 열고 선택된 folder scan 시작
    // 입력: 없음
    // 출력: 없음
    void openFolder();

    // 목적: UI thread를 차단하지 않고 지정 folder의 catalog scan 시작
    // 입력: folderPath: scan할 folder 경로
    // 출력: 비동기 scan 시작
    void loadFolder(const QString& folderPath);

    // 목적: 선택된 Folder photo를 active Catalog에 등록·resolve하고 Editor에 연결
    // 입력: entry: 사용자가 선택한 CatalogEntry 값
    // 출력: stable PhotoId activation 성공 시 preview 예약, 실패 시 이전 선택 복원
    void showSelectedEntry(const core::catalog::CatalogEntry& entry);

    // 목적: 선택된 catalog-backed photo를 persisted develop state와 함께 editor에 연결
    // 입력: photo: stable PhotoId와 source binding을 포함한 catalog record
    // 출력: 없음
    void showSelectedCatalogPhoto(const core::catalog::CatalogPhotoRecord& photo);

    // 목적: 선택 photo의 replacement source를 기존 identity의 새 baseline으로 수용
    // 입력: 없음
    // 출력: accepted source request를 inline pending 상태로 표시
    void acceptReplacement();

    // 목적: 선택 photo의 replacement source를 새 identity로 등록
    // 입력: 없음
    // 출력: 기존 dirty state 저장 후 accepted source request 표시
    void registerReplacementAsNew();

    // 목적: 선택 photo와 동일한 content의 다른 source locator 선택
    // 입력: 없음
    // 출력: file 선택 후 accepted relink request 표시
    void relinkSource();

    // 목적: source resolution command 제출 결과를 공통 inline 상태로 변환
    // 입력: result: request ID 또는 오류, failureMessage: 사용자용 실패 안내
    // 출력: request가 accepted되면 true
    [[nodiscard]] bool beginSourceResolution(const core::client::SourceRequestResult& result,
                                             const QString& failureMessage);

    // 목적: immutable source request lifecycle을 inline control과 Catalog presentation에 반영
    // 입력: event: initial active requests 또는 accepted·update·issue·terminal transition
    // 출력: pending 상태와 source transition 결과 갱신
    void handleSourceResolutionEvent(const core::client::SourceResolutionEvent& event);

    // 목적: source transition을 현재 Editor selection과 catalog list에 반영
    // 입력: update: 갱신된 기존 photo와 optional 신규 photo
    // 출력: 현재 selection의 Register as New이면 신규 PhotoId로 전환
    void handleSourceBindingUpdated(const core::client::SourceResolutionUpdate& update);

    // 목적: current photo의 source verification/resolution 실패를 inline 상태로 표시
    // 입력: issue: request·photo identity와 technical 오류
    // 출력: pending 해제와 사용자용 실패 안내
    void handleSourceBindingFailed(const core::client::SourceResolutionIssue& issue);

    // 목적: source request terminal cancellation을 inline 상태에 반영
    // 입력: requestId: 취소된 request identity
    // 출력: pending 상태 해제
    void handleSourceBindingCancelled(const core::client::SourceResolutionTerminal& terminal);

    // 목적: 현재 catalog-backed photo의 develop state를 explicit user command로 저장
    // 입력: 없음
    // 출력: 성공 시 persisted baseline 갱신, 실패 시 non-modal 상태 표시
    void saveCurrentPhoto();

    // 목적: 현재 Editor snapshot을 Local graphical export dialog에 연결
    // 입력: 없음
    // 출력: 선택 photo가 처리 가능하면 modal export workflow 실행
    void exportCurrentPhoto();

    // 목적: 현재 catalog-backed photo 저장 command를 실행하고 결과를 UI에 표시
    // 입력: 없음
    // 출력: 저장 성공 또는 저장할 dirty state가 없으면 true
    [[nodiscard]] bool persistCurrentPhoto();

    // 목적: Editor 전환 전 진행 중 Adjustment를 끝내고 persistence mode별 책임 적용
    // 입력: 없음
    // 출력: Runtime 전환 command를 계속 호출할 수 있으면 true
    [[nodiscard]] bool prepareEditorTransition();

    // 목적: page navigation 전 Runtime-owned selection flush와 clear command 실행
    // 입력: 없음
    // 출력: selection이 해제됐거나 원래 없으면 true, flush 실패면 false
    [[nodiscard]] bool releaseEditorSelectionForNavigation();

    // 목적: catalog 전환 또는 window 종료 전에 dirty edit의 저장·폐기·취소 의사 확인
    // 입력: 없음
    // 출력: 호출자가 전환을 계속해도 되면 true
    [[nodiscard]] bool confirmPendingSave();

    // 목적: 중앙 UI를 graphical 또는 console mode로 전환
    // 입력: enabled: console mode 활성화 여부
    // 출력: 없음
    void setConsoleMode(bool enabled);

    // 목적: application UI preference와 product setting을 편집하는 Settings dialog 표시
    // 입력: 없음
    // 출력: accept 시 Export 기본값 저장과 adjustment style 즉시 반영
    void openSettings();

    // 목적: 현재 선택 사진에 대한 develop parameter 변경을 preview와 history에 반영
    // 입력: params: panel에서 변경된 develop parameter 값
    // 출력: 없음
    void applyDevelopParams(const core::types::DevelopParams& params);

    // 목적: 현재 사진의 연속 parameter 조작을 하나의 undo 단계로 시작
    // 입력: 없음
    // 출력: 없음
    void beginDevelopAdjustment();

    // 목적: 현재 사진의 연속 parameter 조작을 완료하고 undo action 상태 갱신
    // 입력: 없음
    // 출력: 없음
    void finishDevelopAdjustment();

    // 목적: 현재 사진의 마지막 develop parameter 변경을 undo
    // 입력: 없음
    // 출력: 없음
    void undoDevelopAdjustment();

    // 목적: 현재 사진의 마지막 undo된 develop parameter 변경을 redo
    // 입력: 없음
    // 출력: 없음
    void redoDevelopAdjustment();

    // 목적: Editor state 변경을 action 활성화와 source-blocked 안내에 반영
    // 입력: state: Qt-free Editor event snapshot을 Qt presentation model로 변환한 immutable state
    // 출력: 없음
    void updateEditorStateUi(const core::orchestration::EditorState& state);

    // 목적: Runtime-owned Develop persistence state를 지속적인 status label로 투영
    // 입력: snapshot: mode, Clean/Pending/Failed와 optional typed error
    // 출력: selection과 persistence state에 맞는 localized 상태 표시
    void updateEditorPersistenceUi(const core::client::EditorSnapshot& snapshot);

    // 목적: typed persistence error를 technical detail 없는 localized 재시도 문구로 변환
    // 입력: code: frontend-neutral ClientError category
    // 출력: 사용자가 원인과 explicit Save 재시도를 이해할 수 있는 문구
    [[nodiscard]] QString persistenceFailureMessage(core::client::ClientErrorCode code) const;

    // 목적: 현재 사진 state에 맞춰 Save, undo와 redo action 활성화 갱신
    // 입력: 없음
    // 출력: 없음
    void updateEditorActions();

    catalog::CatalogListWidget* m_catalogWidget{nullptr};
    editor::PresetPanel* m_presetPanel{nullptr};
    editor::DevelopPanel* m_developPanel{nullptr};
    catalog::SourceResolutionWidget* m_sourceResolutionWidget{nullptr};
    editor::PreviewWidget* m_previewWidget{nullptr};
    std::unique_ptr<facade::QtDisplayPresentationAdapter> m_displayPresentationAdapter;
    enum class EditorViewRole
    {
        Normal,
        Crop,
        Mask
    };
    EditorViewRole m_viewRole{EditorViewRole::Normal};
    editor::LocalMaskPanel* m_localMaskPanel{nullptr};
    QWidget* m_localMaskContainer{nullptr};
    editor::LocalMaskOverlay* m_localMaskOverlay{nullptr};
    QAction* m_localMaskAction{nullptr};
    QLabel* m_histogramContextLabel{nullptr};
    bool m_maskEntryPending{false};
    bool m_globalGestureStarted{false};
    bool m_presentingEditorSnapshot{false};
    std::optional<core::client::PreviewFrameSnapshot> m_cachedNormalFrame;
    core::client::PreviewSourceBindingToken m_cachedNormalToken;
    std::optional<core::client::PreviewEditableSourceFrameSnapshot> m_maskDisplayFrame;
    std::optional<core::client::PreviewDetailFrameSnapshot> m_maskDisplayDetail;
    std::optional<core::client::PreviewComparisonCommandState> m_pendingComparisonCommand;
    core::client::ClientPhotoId m_pendingComparisonPhotoId;
    core::client::PreviewSourceBindingToken m_pendingComparisonSourceToken;
    std::unique_ptr<editor::LocalMaskController> m_localMaskController;
    console::ConsoleModeWidget* m_consoleWidget{nullptr};
    core::client::ICatalogPhotoClient* m_catalogPhotoClient{nullptr};
    core::client::ICatalogCullingClient* m_catalogCullingClient{nullptr};
    core::client::ICatalogInclusionClient* m_catalogInclusionClient{nullptr};
    core::client::ICatalogProjectClient* m_catalogProjectClient{nullptr};
    core::client::ICatalogFolderClient* m_catalogFolderClient{nullptr};
    core::client::ICatalogSessionClient* m_catalogSessionClient{nullptr};
    core::client::IEditorClient* m_editorClient{nullptr};
    core::client::IEditorRecipeClient* m_editorRecipeClient{nullptr};
    core::client::IPreviewEditableSourceClient* m_previewEditableSourceClient{nullptr};
    core::client::IRuntimeResourceSettingsClient* m_resourceSettingsClient{nullptr};
    core::client::IEditorStateEventSource* m_editorStateEventSource{nullptr};
    core::client::IFolderImportClient* m_folderImportClient{nullptr};
    core::client::IFolderImportEventSource* m_folderImportEventSource{nullptr};
    core::client::ICatalogThumbnailClient* m_catalogThumbnailClient{nullptr};
    core::client::ICatalogThumbnailEventSource* m_catalogThumbnailEventSource{nullptr};
    core::client::IPreviewPresentationClient* m_previewPresentationClient{nullptr};
    core::client::IPreviewComparisonClient* m_previewComparisonClient{nullptr};
    core::client::IPreviewCropEditingClient* m_previewCropEditingClient{nullptr};
    core::client::IPreviewDetailClient* m_previewDetailClient{nullptr};
    core::client::IPreviewPresentationEventSource* m_previewPresentationEventSource{nullptr};
    core::client::ISourceResolutionClient* m_sourceResolutionClient{nullptr};
    core::client::ISourceResolutionEventSource* m_sourceResolutionEventSource{nullptr};
    core::client::IPresetClient* m_presetClient{nullptr};
    QtActivityAdapter* m_activityAdapter{nullptr};
    core::client::EditorStateSubscriptionHandle m_editorStateSubscription;
    core::client::ActivitySubscriptionHandle m_activitySubscription;
    core::client::FolderOperationSubscriptionHandle m_folderOperationSubscription;
    core::client::CatalogThumbnailSubscriptionHandle m_catalogThumbnailSubscription;
    core::client::PreviewPresentationSubscriptionHandle m_previewPresentationSubscription;
    core::client::SourceResolutionSubscriptionHandle m_sourceResolutionSubscription;
    core::client::IExportClient* m_exportClient{nullptr};
    core::client::IExportEventSource* m_exportEventSource{nullptr};
    core::client::IExportDefaultsClient* m_exportDefaultsClient{nullptr};
    QSettings* m_applicationSettings{nullptr};
    core::client::IWorkerProfileClient* m_workerProfileClient{nullptr};
    core::client::IWorkerHealthClient* m_workerHealthClient{nullptr};
    core::client::IWorkerHealthEventSource* m_workerHealthEventSource{nullptr};
    core::client::ICatalogStartupSettingsClient* m_catalogStartupSettingsClient{nullptr};
    CatalogStartupNotice m_catalogStartupNotice;
    QStackedWidget* m_contentStack{nullptr};
    EdgeDrawerWorkspace* m_workspace{nullptr};
    QLabel* m_persistenceLabel{nullptr};
    QLabel* m_activityLabel{nullptr};
    QProgressBar* m_activityProgressBar{nullptr};
    QToolButton* m_cancelActivityButton{nullptr};
    QTimer* m_activityHideTimer{nullptr};
    std::optional<core::client::ActivityId> m_cancelActivityId;
    std::optional<core::client::PreviewExactDetailParent> m_normalDetailParent;
    std::optional<core::client::PreviewExactDetailParent> m_cropDetailParent;
    std::optional<core::client::PreviewRequestId> m_legacyNormalRequest;
    std::optional<core::client::PreviewSourceGeometry> m_legacyNormalGeometry;
    std::optional<core::client::PreviewFrameProjection> m_presentedCropProjection;
    std::optional<core::client::ClientPhotoId> m_presentedPreviewPhoto;
    core::client::PreviewSourceBindingToken m_presentedSourceToken;
    bool m_normalHasPixels{false};
    bool m_cropHasPixels{false};
    bool m_normalHasCanonicalProjection{false};
    core::client::PreviewPresentationEventSequence m_lastPreviewEventSequence;
    QAction* m_newCatalogAction{nullptr};
    QAction* m_openCatalogAction{nullptr};
    QAction* m_closeCatalogAction{nullptr};
    QAction* m_importFolderAction{nullptr};
    QAction* m_openFolderAction{nullptr};
    QAction* m_saveDevelopAction{nullptr};
    QAction* m_exportAction{nullptr};
    QAction* m_consoleModeAction{nullptr};
    QAction* m_undoDevelopAction{nullptr};
    QAction* m_redoDevelopAction{nullptr};
    QAction* m_settingsAction{nullptr};
    QAction* m_distractionFreeAction{nullptr};
    QAction* m_hardClippingOverlayAction{nullptr};
    QAction* m_sourcePixelsAction{nullptr};
    QAction* m_beforePreviewAction{nullptr};
    QAction* m_splitPreviewAction{nullptr};
    QAction* m_cropAction{nullptr};
    QAction* m_resetCropAction{nullptr};
    QAction* m_rotateCounterclockwiseAction{nullptr};
    QAction* m_rotateClockwiseAction{nullptr};
    QWidget* m_cropControlsWidget{nullptr};
    QToolButton* m_applyCropButton{nullptr};
    QAction* m_createProjectAction{nullptr};
    QAction* m_renameProjectAction{nullptr};
    QAction* m_removeProjectAction{nullptr};
    QAction* m_addSelectedPhotosToProjectAction{nullptr};
    QAction* m_removeSelectedPhotosFromProjectAction{nullptr};
    QAction* m_pickSelectedPhotosAction{nullptr};
    QAction* m_rejectSelectedPhotosAction{nullptr};
    QAction* m_clearSelectedCullingAction{nullptr};
    QAction* m_excludeSelectedPhotosAction{nullptr};
    QAction* m_restoreSelectedPhotosAction{nullptr};
    QToolButton* m_previousCatalogPageButton{nullptr};
    QToolButton* m_nextCatalogPageButton{nullptr};
    QComboBox* m_catalogFolderScopeComboBox{nullptr};
    QComboBox* m_catalogProjectScopeComboBox{nullptr};
    QComboBox* m_catalogInclusionFilterComboBox{nullptr};
    QComboBox* m_catalogCullingFilterComboBox{nullptr};
    QToolButton* m_catalogProjectMenuButton{nullptr};
    std::optional<core::client::CatalogPhotoPage> m_catalogPhotoPage;
    std::optional<core::client::CatalogPhotoPageRequest> m_catalogPhotoPageRequest;
    std::optional<QString> m_catalogFolderPath;
    std::optional<core::catalog::ProjectId> m_catalogProjectId;
    core::client::CatalogInclusionFilter m_catalogInclusionFilter{core::client::CatalogInclusionFilter::IncludedOnly};
    core::client::CatalogCullingFilter m_catalogCullingFilter{core::client::CatalogCullingFilter::All};
    QHash<qint64, core::client::SourceRequestId> m_sourceResolutionRequests;
    bool m_folderOperationActive{false};
    bool m_observingDisplayScreen{false};
};

}  // namespace flexraw::ui::mainwindow
