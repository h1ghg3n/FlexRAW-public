#pragma once

#include <memory>

#include "editor_client.h"
#include "runtime_resource_settings_client.h"

namespace flexraw::core::client
{
class ICatalogCullingClient;
class ICatalogInclusionClient;
class ISourceResolutionEventSource;
class IPresetClient;
class IRuntimeResourceSettingsClient;
}  // namespace flexraw::core::client

namespace flexraw::core::orchestration
{
class CatalogOrchestrator;
class EditorOrchestrator;
class ExportOrchestrator;
class IPreviewPipeline;
class PreviewOrchestrator;
class PresetOrchestrator;
class QtSourceResolutionEventSource;
}  // namespace flexraw::core::orchestration

namespace flexraw::runtime
{

class RuntimePreviewResources;

class ProductRuntime final
{
public:
    // 목적: 주입된 Preview와 Export capability로 공유 product operation owner graph 구성
    // 입력: Preview/Export authority, persistence mode, owned resource 설정과 default-off mask processing capability
    // 출력: Catalog, Editor, Source Resolution과 Export lifecycle을 소유한 Product Runtime
    ProductRuntime(
        std::unique_ptr<core::orchestration::IPreviewPipeline> previewPipeline,
        std::unique_ptr<core::orchestration::ExportOrchestrator> exportOrchestrator,
        core::client::EditorPersistenceMode editorPersistenceMode = core::client::EditorPersistenceMode::ExplicitOnly,
        std::unique_ptr<core::client::IRuntimeResourceSettingsClient> resourceSettings = nullptr,
        bool localMaskProcessingAvailable = false);

    // 목적: 같은 pool을 빌리는 실제 Preview pipeline과 resource ownership을 함께 수신
    // 입력: resource owner, Preview/Export pipeline, persistence mode와 Mask/Local 설정 연결 선택
    // 출력: worker 종료보다 늦게 resource를 해제하는 Runtime
    ProductRuntime(std::unique_ptr<RuntimePreviewResources> previewResources,
                   std::unique_ptr<core::orchestration::IPreviewPipeline> previewPipeline,
                   std::unique_ptr<core::orchestration::ExportOrchestrator> exportOrchestrator,
                   core::client::EditorPersistenceMode editorPersistenceMode,
                   bool localMaskProcessingAvailable = false,
                   bool localExportResourceSettingsAvailable = false);

    // 목적: downstream consumer보다 늦게 Export, Editor, Source event, Catalog와 Preview owner를 역순 정리
    // 입력: 없음
    // 출력: active operation resource가 dependency보다 먼저 정리됨
    ~ProductRuntime();

    ProductRuntime(const ProductRuntime&) = delete;
    ProductRuntime& operator=(const ProductRuntime&) = delete;

    // 목적: Composition Root가 Catalog-backed client와 transitional Qt adapter를 같은 authority에 연결
    // 입력: 없음
    // 출력: Product Runtime lifetime 동안 유효한 Catalog Orchestrator 참조
    [[nodiscard]] core::orchestration::CatalogOrchestrator& catalogOrchestrator() noexcept;

    // 목적: Adapter가 공유 Catalog 선별 mutation authority를 Product Contract로 소비
    // 입력: 없음
    // 출력: Product Runtime lifetime 동안 유효한 Catalog culling client 참조
    [[nodiscard]] core::client::ICatalogCullingClient& catalogCullingClient() noexcept;

    // 목적: Adapter가 공유 Catalog 등록 포함 mutation authority를 Product Contract로 소비
    // 입력: 없음
    // 출력: Product Runtime lifetime 동안 유효한 Catalog inclusion client 참조
    [[nodiscard]] core::client::ICatalogInclusionClient& catalogInclusionClient() noexcept;

    // 목적: Composition Root가 Editor client와 transitional Qt adapter를 같은 session owner에 연결
    // 입력: 없음
    // 출력: Product Runtime lifetime 동안 유효한 Editor Orchestrator 참조
    [[nodiscard]] core::orchestration::EditorOrchestrator& editorOrchestrator() noexcept;

    // 목적: Adapter가 공유 Catalog source lifecycle의 frontend-neutral event를 구독
    // 입력: 없음
    // 출력: Product Runtime lifetime 동안 유효한 Source Resolution event source 참조
    [[nodiscard]] core::client::ISourceResolutionEventSource& sourceResolutionEventSource() noexcept;

    // 목적: Adapter가 Catalog-scoped 사용자 preset use case를 Product Contract로 소비
    // 입력: 없음
    // 출력: Product Runtime lifetime 동안 유효한 Preset client 참조
    [[nodiscard]] core::client::IPresetClient& presetClient() noexcept;

    // 목적: Composition Root가 Export product adapter를 공유 scheduling authority에 연결
    // 입력: 없음
    // 출력: Product Runtime lifetime 동안 유효한 Export Orchestrator 참조
    [[nodiscard]] core::orchestration::ExportOrchestrator& exportOrchestrator() noexcept;

    // 목적: 주입된 resource 설정 capability만 neutral client로 공개
    // 입력: 없음
    // 출력: Runtime lifetime에 종속된 client 또는 capability 미구성 시 nullptr
    [[nodiscard]] core::client::IRuntimeResourceSettingsClient* resourceSettingsClient() noexcept;

private:
    std::unique_ptr<core::client::IRuntimeResourceSettingsClient> m_resourceSettings;
    std::unique_ptr<RuntimePreviewResources> m_previewResources;
    std::unique_ptr<core::orchestration::PreviewOrchestrator> m_previewOrchestrator;
    std::unique_ptr<core::orchestration::CatalogOrchestrator> m_catalogOrchestrator;
    std::unique_ptr<core::orchestration::QtSourceResolutionEventSource> m_sourceResolutionEventSource;
    std::unique_ptr<core::orchestration::EditorOrchestrator> m_editorOrchestrator;
    std::unique_ptr<core::orchestration::PresetOrchestrator> m_presetOrchestrator;
    std::unique_ptr<core::orchestration::ExportOrchestrator> m_exportOrchestrator;
};

}  // namespace flexraw::runtime
