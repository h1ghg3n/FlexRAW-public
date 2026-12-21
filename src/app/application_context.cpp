#include "application_context.h"

#include <memory>
#include <stdexcept>
#include <utility>

#include <QDir>
#include <QFileInfo>
#include <QSettings>
#include <QStandardPaths>

#include "catalog_editor_facade.h"
#include "catalog_orchestrator.h"
#include "catalog_session_orchestrator.h"
#include "catalog_thumbnail_orchestrator.h"
#include "catalog_thumbnail_pipeline.h"
#include "current_path_identity_service.h"
#include "current_process_memory_probe.h"
#include "current_system_memory_probe.h"
#include "display_profile_service.h"
#include "editor_orchestrator.h"
#include "export_orchestrator.h"
#include "export_pipeline.h"
#include "managed_catalog_session.h"
#include "preview_cache.h"
#include "preview_pipeline.h"
#include "product_export_client_adapter.h"
#include "product_runtime.h"
#include "qt_catalog_startup_settings_adapter.h"
#include "qt_export_settings_adapter.h"
#include "qt_worker_health_event_adapter.h"
#include "qt_worker_profile_settings_adapter.h"
#include "remote_export_execution_adapter.h"
#include "remote_render_executor.h"
#include "runtime_preview_resources.h"
#include "worker_health_orchestrator.h"
#include "worker_health_probe_adapter.h"

#if defined(_WIN32)
#include "windows_display_profile_service.h"
#include "windows_display_target_resolver.h"
#endif

namespace flexraw::app
{
namespace
{

// 목적: opt-in composition 검증의 저장소를 명시한 절대 profile 아래로 제한
// 입력: 비어 있으면 기존 OS profile, 아니면 호출자가 소유한 절대 directory
// 출력: 생성된 profile root 또는 startup 오류
[[nodiscard]] QString resolveIsolatedProfileRoot(const QString& root)
{
    if (root.isEmpty())
    {
        return {};
    }
    const QFileInfo info(root);
    if (!info.isAbsolute() || !QDir().mkpath(info.absoluteFilePath()))
    {
        throw std::invalid_argument("Isolated Desktop profile must be a writable absolute directory.");
    }
    return QDir::cleanPath(info.absoluteFilePath());
}

// 목적: 기본 application settings 또는 instance-local INI owner 생성
// 입력: 검증된 optional profile root
// 출력: Runtime과 별도로 App이 소유하는 settings
[[nodiscard]] std::unique_ptr<QSettings> createApplicationSettings(const QString& root)
{
    return root.isEmpty() ? std::make_unique<QSettings>()
                          : std::make_unique<QSettings>(QDir(root).filePath(QStringLiteral("application.ini")),
                                                        QSettings::IniFormat);
}

// 목적: 격리 session과 GUI startup snapshot에 같은 Managed Catalog 경로 제공
// 입력: 검증된 optional profile root
// 출력: 비어 있으면 기존 adapter의 OS 기본 경로 선택
[[nodiscard]] QString isolatedManagedCatalogPath(const QString& root)
{
    return root.isEmpty() ? QString{} : QDir(root).filePath(QStringLiteral("Flexraw.flexraw-catalog"));
}

// 목적: Preview cache도 격리 profile 또는 기존 OS cache owner에 연결
// 입력: 검증된 optional profile root
// 출력: instance-local cache 또는 기존 기본 cache 경로
[[nodiscard]] QString desktopPreviewCacheRoot(const QString& root)
{
    return root.isEmpty() ? core::preview::defaultPreviewCacheRoot()
                          : QDir(root).filePath(QStringLiteral("preview-cache"));
}

// 목적: startup adapter와 동일 경로/정책을 사용하는 실제 Managed Catalog session 생성
// 입력: 같은 Runtime Catalog, startup client와 optional profile root
// 출력: 기존 production session 또는 별도 INI를 소유한 격리 session
[[nodiscard]] std::unique_ptr<ManagedCatalogSession> createManagedCatalogSession(
    core::orchestration::CatalogOrchestrator& catalog,
    core::client::ICatalogStartupSettingsClient& startup,
    const QString& root)
{
    if (root.isEmpty())
    {
        return std::make_unique<ManagedCatalogSession>(catalog, startup);
    }
    const auto settings = startup.catalogStartupSettings();
    if (settings.hasError())
    {
        throw std::runtime_error("Isolated Desktop Catalog startup settings are unavailable.");
    }
    return std::make_unique<ManagedCatalogSession>(
        catalog,
        std::make_unique<QSettings>(QDir(root).filePath(QStringLiteral("session.ini")), QSettings::IniFormat),
        QString::fromUtf8(settings.value().managedCatalogPath.c_str()),
        settings.value().behavior);
}

// 목적: Desktop host에서 지원되는 current display profile service 생성
// 입력: 없음
// 출력: Windows concrete service 또는 아직 Adapter가 없는 host의 빈 pointer
[[nodiscard]] std::unique_ptr<platform::IDisplayProfileService> createDisplayProfileService()
{
#if defined(_WIN32)
    return std::make_unique<platform::WindowsDisplayProfileService>();
#else
    return {};
#endif
}

// 목적: current Desktop host의 QScreen을 Platform display target에 대응할 resolver 선택
// 입력: 없음
// 출력: Windows Desktop resolver 또는 아직 integration이 없는 host의 빈 callable
[[nodiscard]] ui::facade::DisplayTargetResolver createDisplayTargetResolver()
{
#if defined(_WIN32)
    return platform::resolveWindowsDisplayTarget;
#else
    return {};
#endif
}

// 목적: Managed Catalog startup 결과를 기술 진단 없이 GUI 표시 모델로 변환
// 입력: state: startup open, fallback과 fatal 상태
// 출력: 정상 open·fallback·실패를 구분하는 GUI startup 안내 값
[[nodiscard]] ui::mainwindow::CatalogStartupNotice makeCatalogStartupNotice(const ManagedCatalogStartupState& state)
{
    if (state.usedFallback)
    {
        return {ui::mainwindow::CatalogStartupNoticeKind::RecoveredWithManagedCatalog, state.requestedCatalogPath};
    }
    if (state.fatalError.has_value())
    {
        return {ui::mainwindow::CatalogStartupNoticeKind::StartupCatalogUnavailable, state.requestedCatalogPath};
    }
    if (state.session.isOpen)
    {
        return {ui::mainwindow::CatalogStartupNoticeKind::CatalogOpened, state.session.catalogPath};
    }
    return {};
}

// 목적: Desktop Local/Remote/Auto Export의 시작 상한 구성
// 입력: Runtime 시작 설정에서 검증한 Local 상한
// 출력: Local 사용자 상한, Remote c2와 기존 CPU/RAM 안전 여유를 적용한 설정
[[nodiscard]] core::orchestration::ExportSchedulingConfiguration productionExportSchedulingConfiguration(int localLimit)
{
    core::orchestration::ExportSchedulingConfiguration configuration;
    configuration.localSlotLimit = localLimit;
    configuration.remoteSlotLimit = 2;
    configuration.maximumRemoteDispatchAttempts = 3;
    configuration.enforceLocalResourceReserve = true;
    configuration.reservedLogicalProcessors = 4;
    return configuration;
}

// 목적: Desktop 전용 resource 저장 위치를 Composition에서 선택
// 입력: 검증된 optional isolated profile root
// 출력: GUI 설정과 독립된 Runtime 소유 INI 객체
[[nodiscard]] std::unique_ptr<QSettings> createRuntimeResourceSettings(const QString& root)
{
    const QString directory =
        root.isEmpty() ? QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation) : root;
    if (directory.isEmpty() || !QDir().mkpath(directory))
    {
        throw std::runtime_error("Desktop Runtime configuration directory is unavailable.");
    }
    return std::make_unique<QSettings>(QDir(directory).filePath(QStringLiteral("runtime.ini")), QSettings::IniFormat);
}

// 목적: 설정과 pool을 먼저 만들고 같은 pool의 실제 Preview consumer를 Runtime에 전달
// 입력: profile root, App-owned Platform services와 default-off Mask capability
// 출력: worker보다 오래 사는 resource owner를 가진 ProductRuntime
[[nodiscard]] std::unique_ptr<runtime::ProductRuntime> createDesktopProductRuntime(
    const QString& root,
    platform::IPathIdentityService& paths,
    platform::ISystemMemoryProbe* memory,
    platform::IProcessMemoryProbe* processMemory,
    bool masks)
{
    auto resources = std::make_unique<runtime::RuntimePreviewResources>(
        createRuntimeResourceSettings(root), core::client::RuntimeResourceLaunchOverrides{}, true);
    auto preview = std::make_unique<core::orchestration::FilePreviewPipeline>(desktopPreviewCacheRoot(root),
                                                                              resources->computePermitPool());
    auto exporter = std::make_unique<core::orchestration::ExportOrchestrator>(
        std::make_unique<core::orchestration::FileExportPipeline>(paths, &resources->computePermitPool()),
        std::make_unique<worker::client::RemoteExportExecutionAdapter>(
            std::make_unique<worker::client::RemoteRenderExecutor>()),
        memory,
        processMemory,
        productionExportSchedulingConfiguration(resources->localExportSlotLimitForStartup()));
    return std::make_unique<runtime::ProductRuntime>(
        std::move(resources), std::move(preview), std::move(exporter), desktopEditorPersistenceMode(), masks, true);
}

}  // namespace

// 목적: Desktop Composition Root가 선택하는 Develop persistence mode 공개
// 입력: 없음
// 출력: Runtime-owned autosave를 활성화하는 Desktop mode
core::client::EditorPersistenceMode desktopEditorPersistenceMode() noexcept
{
    return core::client::EditorPersistenceMode::AutoSave;
}

// 목적: production preview/export/Catalog thumbnail, editor session과 MainWindow 객체 그래프 조립
// 입력: default-off Mask editing capability와 optional 격리 profile 절대 경로
// 출력: 실행 가능한 application context
ApplicationContext::ApplicationContext(bool localMaskEditingAvailable, const QString& isolatedProfileRoot)
    : m_isolatedProfileRoot(resolveIsolatedProfileRoot(isolatedProfileRoot)),
      m_pathIdentityService(platform::createCurrentPathIdentityService()),
      m_displayProfileService(createDisplayProfileService()),
      m_systemMemoryProbe(platform::createCurrentSystemMemoryProbe()),
      m_processMemoryProbe(platform::createCurrentProcessMemoryProbe()),
      m_productRuntime(createDesktopProductRuntime(m_isolatedProfileRoot,
                                                   *m_pathIdentityService,
                                                   m_systemMemoryProbe.get(),
                                                   m_processMemoryProbe.get(),
                                                   localMaskEditingAvailable)),
      m_catalogThumbnailOrchestrator(std::make_unique<core::orchestration::CatalogThumbnailOrchestrator>(
          std::make_unique<core::orchestration::FileCatalogThumbnailPipeline>())),
      m_applicationSettings(createApplicationSettings(m_isolatedProfileRoot)),
      m_catalogStartupSettings(std::make_unique<ui::settings::QtCatalogStartupSettingsAdapter>(
          *m_applicationSettings, isolatedManagedCatalogPath(m_isolatedProfileRoot))),
      m_managedCatalogSession(createManagedCatalogSession(
          m_productRuntime->catalogOrchestrator(), *m_catalogStartupSettings, m_isolatedProfileRoot)),
      m_catalogSessionOrchestrator(std::make_unique<core::orchestration::CatalogSessionOrchestrator>(
          m_productRuntime->catalogOrchestrator(), m_productRuntime->editorOrchestrator())),
      m_catalogEditorFacade(
          std::make_unique<ui::facade::CatalogEditorFacade>(m_productRuntime->catalogOrchestrator(),
                                                            *m_catalogSessionOrchestrator,
                                                            *m_catalogThumbnailOrchestrator,
                                                            m_productRuntime->editorOrchestrator(),
                                                            m_productRuntime->sourceResolutionEventSource())),
      m_exportSettings(std::make_unique<ui::settings::QtExportSettingsAdapter>(*m_applicationSettings)),
      m_workerProfileSettings(std::make_unique<ui::settings::QtWorkerProfileSettingsAdapter>(*m_applicationSettings)),
      m_workerHealthOrchestrator(std::make_unique<core::orchestration::WorkerHealthOrchestrator>(
          *m_workerProfileSettings, std::make_unique<worker::client::WorkerHealthProbeAdapter>())),
      m_workerHealthEventAdapter(
          std::make_unique<ui::settings::QtWorkerHealthEventAdapter>(*m_workerHealthOrchestrator)),
      m_exportClientAdapter(std::make_unique<runtime::ProductExportClientAdapter>(
          m_productRuntime->exportOrchestrator(), *m_workerProfileSettings)),
      m_mainWindow(std::make_unique<ui::mainwindow::MainWindow>(
          *m_catalogEditorFacade,
          m_productRuntime->presetClient(),
          *m_exportClientAdapter,
          *m_exportClientAdapter,
          *m_exportSettings,
          *m_applicationSettings,
          *m_workerProfileSettings,
          makeCatalogStartupNotice(m_managedCatalogSession->startupState()),
          m_workerHealthOrchestrator.get(),
          m_workerHealthEventAdapter.get(),
          m_catalogStartupSettings.get(),
          m_displayProfileService.get(),
          createDisplayTargetResolver(),
          nullptr,
          nullptr,
          localMaskEditingAvailable ? &m_productRuntime->editorOrchestrator() : nullptr,
          localMaskEditingAvailable ? &m_productRuntime->editorOrchestrator() : nullptr,
          m_productRuntime->resourceSettingsClient()))
{}

// 목적: UI보다 늦게 Orchestrator가 종료되도록 owned 객체를 역순 정리
// 입력: 없음
// 출력: 없음
ApplicationContext::~ApplicationContext() = default;

// 목적: context가 소유한 primary MainWindow 반환
// 입력: 없음
// 출력: application lifetime 동안 유효한 MainWindow 참조
ui::mainwindow::MainWindow& ApplicationContext::mainWindow()
{
    return *m_mainWindow;
}

}  // namespace flexraw::app
