#include <functional>
#include <memory>
#include <optional>
#include <vector>

#include <QColor>
#include <QColorSpace>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFileInfo>
#include <QImage>
#include <QSettings>
#include <QTemporaryDir>
#include <QThread>

#include <gtest/gtest.h>

#include "application_context.h"
#include "catalog_culling_client.h"
#include "catalog_inclusion_client.h"
#include "catalog_orchestrator.h"
#include "catalog_photo_client.h"
#include "compute_permit_pool.h"
#include "editor_client.h"
#include "editor_orchestrator.h"
#include "export_orchestrator.h"
#include "export_pipeline.h"
#include "preset_client.h"
#include "preview_pipeline.h"
#include "product_runtime.h"
#include "runtime_resource_settings.h"
#include "source_resolution_client.h"

namespace flexraw::runtime
{
namespace
{

class DormantPreviewPipeline final : public core::orchestration::IPreviewPipeline
{
public:
    // 목적: Product Runtime ownership test에서 실행될 필요가 없는 Preview를 명시적으로 종료
    // 입력: request/tier/cancellationToken: interface 일치를 위한 미사용 Preview context
    // 출력: test 전용 Cancelled 오류
    [[nodiscard]] core::orchestration::PreviewPipelineResult render(const core::orchestration::PreviewRequest&,
                                                                    core::orchestration::PreviewTier,
                                                                    const core::types::CancellationToken&) override
    {
        return core::orchestration::PreviewPipelineResult::failure(
            {core::types::ErrorCode::Cancelled, QStringLiteral("Product Runtime test does not render previews.")});
    }
};

class DormantExportPipeline final : public core::orchestration::IExportPipeline
{
public:
    // 목적: Product Runtime ownership test에서 실행될 필요가 없는 Export를 명시적으로 종료
    // 입력: request/cancellationToken/progress: interface 일치를 위한 미사용 Export context
    // 출력: test 전용 Cancelled 오류
    [[nodiscard]] core::orchestration::ExportPipelineResult execute(
        const core::orchestration::ExportRequest&,
        const core::types::CancellationToken&,
        const core::orchestration::ExportProgressCallback&) const override
    {
        return core::orchestration::ExportPipelineResult::failure(
            {core::types::ErrorCode::Cancelled, QStringLiteral("Product Runtime test does not export files.")});
    }
};

// 목적: Product Runtime의 QObject owner와 queued event test에 필요한 application instance 보장
// 입력: 없음
// 출력: process lifetime 동안 유지되는 QCoreApplication instance
void ensureCoreApplication()
{
    if (QCoreApplication::instance() != nullptr)
    {
        return;
    }
    static int argumentCount = 1;
    static char applicationName[] = "flexraw_product_runtime_tests";
    static char* arguments[] = {applicationName, nullptr};
    static QCoreApplication application(argumentCount, arguments);
}

TEST(DesktopApplicationContextTest, SelectsRuntimeOwnedEditorAutoSaveMode)
{
    EXPECT_EQ(core::client::EditorPersistenceMode::AutoSave, ::flexraw::app::desktopEditorPersistenceMode());
}

// 목적: 실제 Runtime worker의 queued source/frame 완료를 bounded하게 관찰
// 입력: 만족할 조건
// 출력: 제한 시간 내 완료 여부
bool awaitRuntimeMask(const std::function<bool()>& ready)
{
    QElapsedTimer timer;
    timer.start();
    while (!ready() && timer.elapsed() < 5000)
    {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        QThread::msleep(1);
    }
    return ready();
}

TEST(ProductRuntimeTest, ExplicitMaskCapabilityUsesSameEditorAndDefaultsOff)
{
    ensureCoreApplication();
    for (const bool enabled : {false, true})
    {
        SCOPED_TRACE(enabled);
        QTemporaryDir directory;
        ASSERT_TRUE(directory.isValid());
        const auto path = directory.filePath(QStringLiteral("source.png"));
        QImage source(53, 37, QImage::Format_RGBA8888);
        source.fill(QColor(80, 100, 140));
        source.setColorSpace(QColorSpace(QColorSpace::SRgb));
        ASSERT_TRUE(source.save(path));
        core::orchestration::ComputePermitPool permits(1);
        QObject observer;
        std::optional<core::orchestration::PreviewResult> frame;
        auto pipeline = std::make_unique<core::orchestration::FilePreviewPipeline>(
            directory.filePath(QStringLiteral("cache")), permits);
        auto exporter =
            std::make_unique<core::orchestration::ExportOrchestrator>(std::make_unique<DormantExportPipeline>(), 1);
        auto runtime = enabled ? std::make_unique<ProductRuntime>(std::move(pipeline),
                                                                  std::move(exporter),
                                                                  core::client::EditorPersistenceMode::ExplicitOnly,
                                                                  nullptr,
                                                                  true)
                               : std::make_unique<ProductRuntime>(std::move(pipeline), std::move(exporter));
        auto& catalog = runtime->catalogOrchestrator();
        auto& editor = runtime->editorOrchestrator();
        ASSERT_TRUE(catalog.openCatalog(directory.filePath(QStringLiteral("catalog.db"))).hasValue());
        const core::types::FileDescriptor descriptor{
            path, QStringLiteral("png"), QStringLiteral("source.png"), core::types::SupportedFileKind::RasterImage};
        const auto registered = catalog.registerPhoto({descriptor, core::types::FileScanStatus::Ready});
        ASSERT_TRUE(registered.hasValue());
        ASSERT_TRUE(awaitRuntimeMask([&] {
            const auto photo = catalog.resolvePhoto(registered.value());
            return photo.hasValue() && core::types::hasSourceContentHash(photo.value().photo.fingerprint);
        }));
        QObject::connect(&editor,
                         &core::orchestration::EditorOrchestrator::previewUpdated,
                         &observer,
                         [&](const auto& value) { frame = value; });
        ASSERT_TRUE(editor.selectCatalogPhoto(registered.value(), {64, 48}).hasValue());
        ASSERT_TRUE(awaitRuntimeMask(
            [&] { return frame && !editor.activePreviewContext(core::client::PreviewFrameRole::Normal); }));
        ASSERT_TRUE(frame->frameProjection);
        const auto snapshot = editor.editorSnapshot();
        EXPECT_EQ(snapshot.persistenceMode, core::client::EditorPersistenceMode::ExplicitOnly);
        EXPECT_EQ(snapshot.localMaskMutationAvailable, enabled);
        core::client::IEditorRecipeClient& recipe = editor;
        const auto started = recipe.beginLocalMaskEdit({{snapshot.photoId, snapshot.contentRevision},
                                                        frame->frameProjection->projectionId,
                                                        std::nullopt,
                                                        core::client::NewLocalMaskKind::LinearGradient});
        if (enabled)
        {
            ASSERT_TRUE(started.hasValue());
            ASSERT_TRUE(started.value().localMaskDraft);
            ASSERT_TRUE(recipe.cancelLocalMaskEdit(started.value().localMaskDraft->sessionId).hasValue());
        }
        else
        {
            ASSERT_TRUE(started.hasError());
            EXPECT_EQ(started.error().code, core::client::ClientErrorCode::UnsupportedFormat);
        }
        EXPECT_FALSE(editor.editorSnapshot().localMaskDraft);
        EXPECT_FALSE(editor.editorSnapshot().canUndo);
        EXPECT_EQ(runtime->exportOrchestrator().schedulingMetrics().submitted, 0U);
    }
}

TEST(ProductRuntimeTest, OwnsOptionalResourceSettingsWithoutChangingExecutionAuthority)
{
    ensureCoreApplication();
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    auto settings = std::make_unique<RuntimeResourceSettings>(std::make_unique<QSettings>(
        QDir(directory.path()).filePath(QStringLiteral("runtime.ini")), QSettings::IniFormat));
    auto* const expected = settings.get();
    ProductRuntime runtime(
        std::make_unique<DormantPreviewPipeline>(),
        std::make_unique<core::orchestration::ExportOrchestrator>(std::make_unique<DormantExportPipeline>(), 1),
        core::client::EditorPersistenceMode::ExplicitOnly,
        std::move(settings));
    EXPECT_EQ(expected, runtime.resourceSettingsClient());
    ASSERT_TRUE(runtime.resourceSettingsClient()->resourceSettings().hasValue());
    EXPECT_EQ(0U, runtime.exportOrchestrator().schedulingMetrics().submitted);
}

TEST(ProductRuntimeTest, SharesCatalogEditorAndSourceEventAuthorityWithBoundedLifetime)
{
    ensureCoreApplication();
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const QString catalogPath = QDir(directory.path()).filePath(QStringLiteral("runtime.flexraw-catalog"));
    std::vector<core::client::SourceResolutionEvent> events;
    core::client::SourceResolutionSubscriptionHandle subscription;

    {
        ProductRuntime runtime(
            std::make_unique<DormantPreviewPipeline>(),
            std::make_unique<core::orchestration::ExportOrchestrator>(std::make_unique<DormantExportPipeline>(), 1));
        ASSERT_TRUE(runtime.catalogOrchestrator().openCatalog(catalogPath).hasValue());
        EXPECT_EQ(runtime.exportOrchestrator().schedulingMetrics().submitted, 0U);
        EXPECT_EQ(&runtime.catalogCullingClient(),
                  static_cast<core::client::ICatalogCullingClient*>(&runtime.catalogOrchestrator()));
        EXPECT_EQ(&runtime.catalogInclusionClient(),
                  static_cast<core::client::ICatalogInclusionClient*>(&runtime.catalogOrchestrator()));

        core::client::IPresetClient& presetClient = runtime.presetClient();
        const core::client::PresetListResult presets = presetClient.listPresets();
        ASSERT_TRUE(presets.hasValue());
        EXPECT_TRUE(presets.value().empty());

        core::client::ICatalogPhotoClient& catalogPhotoClient = runtime.catalogOrchestrator();
        const core::client::CatalogPhotoPageResult page =
            catalogPhotoClient.queryPhotoPage(core::client::CatalogPhotoPageRequest{});
        ASSERT_TRUE(page.hasValue());
        EXPECT_TRUE(page.value().photos.empty());

        core::client::IEditorClient& editorClient = runtime.editorOrchestrator();
        EXPECT_FALSE(editorClient.editorSnapshot().hasSelection);
        EXPECT_EQ(core::client::EditorPersistenceMode::ExplicitOnly, editorClient.editorSnapshot().persistenceMode);

        const core::client::SourceResolutionSubscriptionResult subscribed =
            runtime.sourceResolutionEventSource().subscribeToSourceResolution(
                [&events](const core::client::SourceResolutionEvent& event) { events.push_back(event); });
        ASSERT_TRUE(subscribed.hasValue());
        subscription = subscribed.value();
        QCoreApplication::processEvents(QEventLoop::AllEvents, 100);
        ASSERT_EQ(events.size(), 1);
        EXPECT_TRUE(events.front().initial);
    }

    ASSERT_NE(subscription, nullptr);
    EXPECT_FALSE(subscription->isActive());
    QCoreApplication::processEvents(QEventLoop::AllEvents, 100);
    EXPECT_EQ(events.size(), 1);
}

TEST(ProductRuntimeTest, InjectsEditorAutoSaveModeWithoutAdapterOwnership)
{
    ensureCoreApplication();
    ProductRuntime runtime(
        std::make_unique<DormantPreviewPipeline>(),
        std::make_unique<core::orchestration::ExportOrchestrator>(std::make_unique<DormantExportPipeline>(), 1),
        core::client::EditorPersistenceMode::AutoSave);

    EXPECT_EQ(core::client::EditorPersistenceMode::AutoSave,
              runtime.editorOrchestrator().editorSnapshot().persistenceMode);
    EXPECT_EQ(core::client::EditorPersistenceState::Clean,
              runtime.editorOrchestrator().editorSnapshot().persistenceState);
}

}  // namespace
}  // namespace flexraw::runtime
