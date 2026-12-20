#include <algorithm>
#include <array>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <stdexcept>
#include <vector>

#include <QAction>
#include <QApplication>
#include <QColor>
#include <QColorSpace>
#include <QComboBox>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDialogButtonBox>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QMetaObject>
#include <QPointer>
#include <QPushButton>
#include <QSettings>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <QUuid>

#include <gtest/gtest.h>

#include "application_context.h"
#include "catalog_database.h"
#include "catalog_develop_repository.h"
#include "catalog_list_widget.h"
#include "catalog_photo_repository.h"
#include "desktop_launch_options.h"
#include "export_dialog.h"
#include "local_mask_controller.h"
#include "local_mask_panel.h"
#include "preview_widget.h"
#include "runtime_resource_settings.h"
#include "settings_dialog.h"

namespace flexraw::app
{
namespace
{

// 목적: 실제 App worker/event delivery의 완료를 제한 시간 안에서 관찰
// 입력: public consumer에서 확인할 조건
// 출력: 조건 충족 여부
bool awaitDesktop(const std::function<bool()>& ready)
{
    QElapsedTimer timer;
    timer.start();
    while (!ready() && timer.elapsed() < 8000)
    {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        QThread::msleep(1);
    }
    return ready();
}

// 목적: 기존 close guard가 묻는 Save를 실제 modal button으로 선택
// 입력: 실제 MainWindow
// 출력: close event 수락 여부와 예상하지 않은 dialog assertion
bool closeDesktop(ui::mainwindow::MainWindow& window)
{
    QTimer chooseSave;
    QObject::connect(&chooseSave, &QTimer::timeout, &window, [] {
        auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
        if (box && box->button(QMessageBox::Save))
            box->button(QMessageBox::Save)->click();
    });
    QTimer timeout;
    timeout.setSingleShot(true);
    QObject::connect(&timeout, &QTimer::timeout, &window, [] {
        if (auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget()))
        {
            ADD_FAILURE() << "Unexpected Desktop modal prevented the close guard from completing.";
            dialog->reject();
        }
    });
    chooseSave.start(5);
    timeout.start(3000);
    return window.close();
}

class CatalogWriteFault final
{
public:
    // 목적: 임시 Catalog만 대상으로 실제 SQLite 저장 실패를 재현할 별도 connection 소유
    // 입력: fixture 소유 Catalog 절대 경로
    // 출력: fault trigger를 관리하는 test-local owner
    explicit CatalogWriteFault(const QString& path)
        : m_name(QStringLiteral("desktop_write_fault_%1").arg(QUuid::createUuid().toString(QUuid::WithoutBraces))),
          m_database(QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), m_name))
    {
        m_database.setDatabaseName(path);
    }

    // 목적: 실패한 assertion 경로에서도 fixture database와 connection 정리
    // 입력: 없음
    // 출력: test trigger/connection이 남지 않음
    ~CatalogWriteFault()
    {
        if (m_database.isOpen())
            setEnabled(false);
        m_database.close();
        m_database = {};
        QSqlDatabase::removeDatabase(m_name);
    }

    // 목적: 파일 권한이나 제품 schema 수정 없이 임시 row의 실제 INSERT/UPDATE 실패 전환
    // 입력: enabled — 저장 실패 주입 여부
    // 출력: trigger 생성/삭제 성공 여부
    bool setEnabled(bool enabled)
    {
        if (!m_database.isOpen() && !m_database.open())
            return false;
        QSqlQuery query(m_database);
        if (!enabled)
            return query.exec(QStringLiteral("DROP TRIGGER IF EXISTS desktop_fail_insert")) &&
                   query.exec(QStringLiteral("DROP TRIGGER IF EXISTS desktop_fail_update"));
        return query.exec(QStringLiteral("CREATE TRIGGER desktop_fail_insert BEFORE INSERT ON develop_params "
                                         "BEGIN SELECT RAISE(ABORT, 'Desktop composition write fault'); END")) &&
               query.exec(QStringLiteral("CREATE TRIGGER desktop_fail_update BEFORE UPDATE ON develop_params "
                                         "BEGIN SELECT RAISE(ABORT, 'Desktop composition write fault'); END"));
    }

private:
    QString m_name;
    QSqlDatabase m_database;
};

class DesktopCompositionTest : public ::testing::Test
{
protected:
    // 목적: 실제 Root가 열 임시 Catalog와 fingerprint/geometry를 준비
    // 입력: 없음
    // 출력: 사용자 profile과 무관한 두 Raster 및 초기 recipe
    void SetUp() override
    {
        ASSERT_TRUE(directory.isValid());
        oldFormat = QSettings::defaultFormat();
        oldOrganization = QCoreApplication::organizationName();
        oldApplication = QCoreApplication::applicationName();
        QSettings::setDefaultFormat(QSettings::IniFormat);
        unexpectedSettings = directory.filePath(QStringLiteral("unexpected-default-settings"));
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, unexpectedSettings);
        QSettings::setPath(QSettings::IniFormat, QSettings::SystemScope, unexpectedSettings);
        QCoreApplication::setOrganizationName(QStringLiteral("FlexrawCompositionTest"));
        QCoreApplication::setApplicationName(QStringLiteral("isolated-composition"));
        profile = directory.filePath(QStringLiteral("profile"));
        ASSERT_TRUE(QDir().mkpath(profile));
        catalogPath = QDir(profile).filePath(QStringLiteral("Flexraw.flexraw-catalog"));
        auto database = core::catalog::CatalogDatabase::open(catalogPath);
        ASSERT_TRUE(database.hasValue());
        core::catalog::CatalogPhotoRepository photos(*database.value());
        core::catalog::CatalogDevelopRepository recipes(*database.value());
        initial.crop = {0.1, 0.2, 0.8, 0.9};
        initial.rightAngleRotation = core::types::RightAngleRotation::Clockwise90;
        for (std::size_t i = 0; i < sourcePaths.size(); ++i)
        {
            sourcePaths[i] = directory.filePath(QStringLiteral("source-%1.png").arg(i));
            QImage image(101, 73, QImage::Format_RGBA8888);
            image.setColorSpace(QColorSpace(QColorSpace::SRgb));
            for (int y = 0; y < image.height(); ++y)
                for (int x = 0; x < image.width(); ++x)
                    image.setPixelColor(x, y, QColor(40 + x % 150, 35 + y % 170, 50 + (x + y) % 140));
            ASSERT_TRUE(image.save(sourcePaths[i]));
            const core::types::FileDescriptor source{sourcePaths[i],
                                                     QStringLiteral("png"),
                                                     QFileInfo(sourcePaths[i]).fileName(),
                                                     core::types::SupportedFileKind::RasterImage};
            ASSERT_TRUE(photos.upsert({{source, core::types::FileScanStatus::Ready}}).hasValue());
            const auto photo = photos.findBySourcePath(sourcePaths[i]);
            ASSERT_TRUE(photo.hasValue() && photo.value());
            ids[i] = photo.value()->id;
            QFile file(sourcePaths[i]);
            ASSERT_TRUE(file.open(QIODevice::ReadOnly));
            const QFileInfo info(sourcePaths[i]);
            const core::types::SourceFingerprint fingerprint{
                info.size(),
                info.lastModified().toMSecsSinceEpoch(),
                QCryptographicHash::hash(file.readAll(), QCryptographicHash::Sha256)};
            ASSERT_TRUE(photos.establishSourceFingerprint(ids[i], fingerprint).hasValue());
            ASSERT_TRUE(recipes.saveRecipeState(ids[i], {initial, {}}, 0).hasValue());
        }
    }

    // 목적: 실제 Root를 먼저 파괴해 callback/파일 owner 수명을 검증하고 process-local test 설정 복원
    // 입력: 없음
    // 출력: 사용자 settings를 건드리지 않은 종료
    void TearDown() override
    {
        context.reset();
        QCoreApplication::processEvents();
        EXPECT_TRUE(QDir(unexpectedSettings).entryList(QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot).isEmpty());
        QSettings::setDefaultFormat(oldFormat);
        QCoreApplication::setOrganizationName(oldOrganization);
        QCoreApplication::setApplicationName(oldApplication);
    }

    // 목적: 실제 ApplicationContext를 기본 on 또는 opt-out으로 생성하고 공개 목록/Preview 준비 대기
    // 입력: Mask capability
    // 출력: 생성과 첫 실제 source frame 완료 여부
    bool openDesktop(bool enabled)
    {
        QStringList arguments{QStringLiteral("flexraw"), QStringLiteral("--local-mask-review-profile"), profile};
        if (!enabled)
            arguments.append(QStringLiteral("--disable-local-masks"));
        const auto options = parseDesktopLaunchOptions(arguments);
        context = std::make_unique<ApplicationContext>(options.localMaskEditingAvailable, options.isolatedProfileRoot);
        auto& window = context->mainWindow();
        window.resize(1200, 900);
        window.show();
        RecordProperty("devicePixelRatio", window.devicePixelRatioF());
        return awaitDesktop([&] {
            auto* list = window.findChild<ui::catalog::CatalogListWidget*>();
            auto* pixels = window.findChild<QAction*>(QStringLiteral("previewPixelsAction"));
            return list && list->count() == 2 && !list->selectedPhotos().isEmpty() && pixels && pixels->isEnabled();
        });
    }

    // 목적: Root 내부 getter 없이 B의 공개 frame signal과 기존 버튼으로 실제 Tool 진입
    // 입력: 없음
    // 출력: accepted Tool parent와 mutation controls 준비 여부
    bool openMaskTool()
    {
        auto& window = context->mainWindow();
        auto* controller = window.findChild<ui::editor::LocalMaskController*>();
        auto* tool = window.findChild<QAction*>(QStringLiteral("localMaskAction"));
        auto* linear = window.findChild<QPushButton*>(QStringLiteral("localMaskLinear"));
        if (!controller || !tool || !linear || !tool->isEnabled())
            return false;
        QObject::connect(controller,
                         &ui::editor::LocalMaskController::toolFrameAvailable,
                         &observer,
                         [this](const auto& frame) { toolFrames.push_back(frame); });
        QObject::connect(controller,
                         &ui::editor::LocalMaskController::detailFrameAvailable,
                         &observer,
                         [this](const auto& frame) { detailFrames.push_back(frame); });
        tool->trigger();
        return awaitDesktop([&] { return linear->isEnabled() && !toolFrames.empty(); });
    }

    // 목적: 실제 버튼으로 draft를 만들고 아직 확정하지 않은 EV text 입력
    // 입력: linear/radial button 이름과 EV text
    // 출력: own draft controls 준비 여부
    bool startMask(const QString& kind, const QString& exposure)
    {
        auto& window = context->mainWindow();
        auto* button = window.findChild<QPushButton*>(kind);
        auto* value = window.findChild<QLineEdit*>(QStringLiteral("localMaskExposure"));
        auto* apply = window.findChild<QPushButton*>(QStringLiteral("localMaskApply"));
        if (!button || !value || !apply || !awaitDesktop([&] { return button->isEnabled(); }))
            return false;
        button->click();
        if (!awaitDesktop([&] { return apply->isEnabled(); }))
            return false;
        value->setText(exposure);
        return true;
    }

    // 목적: 실제 MainWindow modal Export dialog를 통해 Local PNG 생성
    // 입력: fixture가 소유하는 새 output path
    // 출력: 완료 후 다시 연 decoded image; 실패/timeout은 빈 image
    QImage exportPng(const QString& output)
    {
        auto& window = context->mainWindow();
        auto* action = window.findChild<QAction*>(QStringLiteral("exportPhotoAction"));
        if (!action || !action->isEnabled())
            return {};
        bool submitted = false;
        bool completed = false;
        QTimer drive;
        QObject::connect(&drive, &QTimer::timeout, &window, [&] {
            auto* dialog = qobject_cast<ui::export_::ExportDialog*>(QApplication::activeModalWidget());
            if (!dialog)
                return;
            auto* path = dialog->findChild<QLineEdit*>(QStringLiteral("exportOutputPathEdit"));
            auto* format = dialog->findChild<QComboBox*>(QStringLiteral("exportFormatCombo"));
            auto* placement = dialog->findChild<QComboBox*>(QStringLiteral("exportExecutionCombo"));
            auto* start = dialog->findChild<QPushButton*>(QStringLiteral("exportStartButton"));
            auto* close = dialog->findChild<QPushButton*>(QStringLiteral("exportCancelButton"));
            if (!path || !format || !placement || !start || !close)
                return;
            if (!submitted)
            {
                format->setCurrentIndex(format->findData(static_cast<int>(core::export_::RasterExportFormat::Png)));
                placement->setCurrentIndex(
                    placement->findData(static_cast<int>(core::client::ExportPlacementPolicy::LocalOnly)));
                path->setText(output);
                submitted = true;
                start->click();
            }
            else if (close->isEnabled() && close->text() == ui::export_::ExportDialog::tr("Close") &&
                     QFileInfo::exists(output))
            {
                completed = true;
                dialog->reject();
            }
        });
        QTimer timeout;
        timeout.setSingleShot(true);
        QObject::connect(&timeout, &QTimer::timeout, &window, [&] {
            if (auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget()))
                dialog->reject();
        });
        drive.start(5);
        timeout.start(8000);
        action->trigger();
        return completed ? QImage(output) : QImage{};
    }

    // 목적: Runtime 저장 결과를 별도 repository에서 mutation 없이 조회
    // 입력: photo index
    // 출력: 실제 persisted 전체 recipe 또는 오류 assertion
    std::optional<core::catalog::CatalogDevelopRecipeState> persisted(std::size_t index)
    {
        auto database = core::catalog::CatalogDatabase::open(catalogPath);
        if (database.hasError())
        {
            ADD_FAILURE() << "Unable to reopen isolated Catalog: " << database.error().message.toStdString();
            return std::nullopt;
        }
        const auto result = core::catalog::CatalogDevelopRepository(*database.value()).loadRecipeState(ids[index]);
        if (result.hasError())
        {
            ADD_FAILURE() << "Unable to observe persisted recipe.";
            return std::nullopt;
        }
        return result.value();
    }

    QTemporaryDir directory;
    QSettings::Format oldFormat{QSettings::NativeFormat};
    QString oldOrganization;
    QString oldApplication;
    QString unexpectedSettings;
    QString profile;
    QString catalogPath;
    std::array<QString, 2> sourcePaths;
    std::array<core::types::PhotoId, 2> ids;
    core::types::DevelopParams initial;
    QObject observer;
    std::vector<core::client::PreviewEditableSourceFrameSnapshot> toolFrames;
    std::vector<core::client::PreviewDetailFrameSnapshot> detailFrames;
    std::unique_ptr<ApplicationContext> context;
};

TEST_F(DesktopCompositionTest, DefaultOffUsesRealCatalogAndOnlyIsolatedStorage)
{
    ASSERT_TRUE(openDesktop(false));
    auto& window = context->mainWindow();
    EXPECT_EQ(window.findChild<ui::editor::LocalMaskPanel*>(), nullptr);
    EXPECT_EQ(window.findChild<ui::editor::LocalMaskController*>(), nullptr);
    EXPECT_TRUE(QFileInfo::exists(catalogPath));
    ASSERT_TRUE(closeDesktop(window));
    context.reset();
    EXPECT_TRUE(QFileInfo::exists(QDir(profile).filePath(QStringLiteral("application.ini"))));
    EXPECT_TRUE(QFileInfo::exists(QDir(profile).filePath(QStringLiteral("session.ini"))));
    EXPECT_TRUE(QFileInfo::exists(QDir(profile).filePath(QStringLiteral("preview-cache"))));
    QSettings application(QDir(profile).filePath(QStringLiteral("application.ini")), QSettings::IniFormat);
    QSettings session(QDir(profile).filePath(QStringLiteral("session.ini")), QSettings::IniFormat);
    EXPECT_EQ(application.status(), QSettings::NoError);
    EXPECT_EQ(session.status(), QSettings::NoError);
}

TEST_F(DesktopCompositionTest, RejectsRelativeProfileBeforeConstructingProductOwners)
{
    EXPECT_THROW(ApplicationContext(false, QStringLiteral("relative-profile")), std::invalid_argument);
}

TEST_F(DesktopCompositionTest, ReadsManualPreviewCpuFromOwnedIsolatedRuntimeStorage)
{
    const QString path = QDir(profile).filePath(QStringLiteral("runtime.ini"));
    {
        runtime::RuntimeResourceSettings settings(std::make_unique<QSettings>(path, QSettings::IniFormat));
        core::client::RuntimeResourceSettingsChoice choice;
        choice.cpuComputePermits = {core::client::ResourceLimitMode::Manual, 4};
        choice.activeRenders = {core::client::ResourceLimitMode::Manual, 7};
        ASSERT_TRUE(settings.saveResourceSettings(choice).hasValue());
    }
    ASSERT_TRUE(openDesktop(false));
    EXPECT_EQ(context->mainWindow().findChild<ui::editor::LocalMaskPanel*>(), nullptr);
    ASSERT_TRUE(closeDesktop(context->mainWindow()));
    context.reset();
    runtime::RuntimeResourceSettings saved(std::make_unique<QSettings>(path, QSettings::IniFormat));
    ASSERT_TRUE(saved.resourceSettings().hasValue());
    EXPECT_EQ(saved.resourceSettings().value().savedChoice.cpuComputePermits.rememberedManualValue, 4U);
    EXPECT_EQ(saved.resourceSettings().value().savedChoice.activeRenders.rememberedManualValue, 7U);
}

TEST_F(DesktopCompositionTest, PerformanceSettingsUseActualRuntimeAndApplyAfterRestart)
{
    using namespace core::client;
    const int threads = QThread::idealThreadCount();
    const int startupAutoCpu = threads <= 1 ? 1 : threads - (threads >= 8 ? 2 : 1);
    const int manualCpu = startupAutoCpu == 3 ? 4 : 3;
    ASSERT_TRUE(openDesktop(false));
    const auto settingsPath = QDir(profile).filePath(QStringLiteral("runtime.ini"));
    const auto inspect = [&](const std::function<void(ui::settings::SettingsDialog&)>& operation) {
        auto& window = context->mainWindow();
        QAction* settings = nullptr;
        for (auto* action : window.findChildren<QAction*>())
            if (action->shortcut() == QKeySequence(QKeySequence::Preferences))
                settings = action;
        ASSERT_NE(settings, nullptr);
        QTimer timeout;
        timeout.setSingleShot(true);
        QObject::connect(&timeout, &QTimer::timeout, &window, [] {
            ADD_FAILURE() << "Settings did not finish.";
            if (auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget()))
                dialog->reject();
        });
        timeout.start(3000);
        QTimer::singleShot(0, &window, [&] {
            auto* dialog = qobject_cast<ui::settings::SettingsDialog*>(QApplication::activeModalWidget());
            if (!dialog)
            {
                ADD_FAILURE() << "Actual Settings dialog unavailable.";
                return;
            }
            operation(*dialog);
            if (dialog->isVisible())
                dialog->reject();
        });
        settings->trigger();
        timeout.stop();
    };
    inspect([](auto& dialog) {
        auto* page = dialog.template findChild<QWidget*>(QStringLiteral("performanceSettingsPage"));
        ASSERT_NE(page, nullptr);
        auto* scopes = page->template findChild<QLabel*>(QStringLiteral("performanceCpuScopes"));
        ASSERT_NE(scopes, nullptr);
        EXPECT_TRUE(scopes->text().contains(QStringLiteral("Preview")));
        EXPECT_TRUE(scopes->text().contains(QStringLiteral("Local Export")));
        auto* cpu = page->template findChild<QComboBox*>(QStringLiteral("performanceCpuMode"));
        auto* number = page->template findChild<QLineEdit*>(QStringLiteral("performanceCpuManual"));
        ASSERT_TRUE(cpu && number);
        cpu->setCurrentIndex(cpu->findData(static_cast<int>(ResourceLimitMode::Manual)));
        EXPECT_GT(number->text().toUInt(), 0U);
        dialog.reject();
    });
    runtime::RuntimeResourceSettings afterCancel(std::make_unique<QSettings>(settingsPath, QSettings::IniFormat));
    EXPECT_FALSE(afterCancel.resourceSettings().value().savedChoice.cpuComputePermits.rememberedManualValue);
    inspect([manualCpu](auto& dialog) {
        for (const auto& prefix : {QStringLiteral("performanceCpu"), QStringLiteral("performanceLocal")})
        {
            auto* mode = dialog.template findChild<QComboBox*>(prefix + QStringLiteral("Mode"));
            auto* number = dialog.template findChild<QLineEdit*>(prefix + QStringLiteral("Manual"));
            ASSERT_TRUE(mode && number);
            mode->setCurrentIndex(mode->findData(static_cast<int>(ResourceLimitMode::Manual)));
            number->setText(prefix.endsWith(QStringLiteral("Cpu")) ? QString::number(manualCpu) : QStringLiteral("2"));
        }
        auto* buttons = dialog.template findChild<QDialogButtonBox*>();
        ASSERT_NE(buttons, nullptr);
        buttons->button(QDialogButtonBox::Ok)->click();
        EXPECT_EQ(dialog.result(), QDialog::Accepted);
    });
    inspect([startupAutoCpu](auto& dialog) {
        auto* cpu = dialog.template findChild<QLabel*>(QStringLiteral("performanceCpuApplication"));
        ASSERT_NE(cpu, nullptr);
        EXPECT_TRUE(cpu->text().contains(QStringLiteral("Restart required")));
        EXPECT_TRUE(cpu->text().contains(QString::number(startupAutoCpu)));
    });
    ASSERT_TRUE(closeDesktop(context->mainWindow()));
    context.reset();
    ASSERT_TRUE(openDesktop(false));
    inspect([manualCpu](auto& dialog) {
        auto* cpu = dialog.template findChild<QLabel*>(QStringLiteral("performanceCpuApplication"));
        auto* local = dialog.template findChild<QLabel*>(QStringLiteral("performanceLocalApplication"));
        ASSERT_TRUE(cpu && local);
        EXPECT_FALSE(cpu->text().contains(QStringLiteral("Restart required")));
        EXPECT_TRUE(cpu->text().contains(QString::number(manualCpu)));
        EXPECT_TRUE(local->text().contains(QStringLiteral("2")));
    });
    ASSERT_TRUE(closeDesktop(context->mainWindow()));
}

TEST_F(DesktopCompositionTest, RefusesUnrepresentableCpuBeforeCreatingWindow)
{
    runtime::RuntimeResourceSettings settings(
        std::make_unique<QSettings>(QDir(profile).filePath(QStringLiteral("runtime.ini")), QSettings::IniFormat));
    core::client::RuntimeResourceSettingsChoice choice;
    choice.cpuComputePermits = {core::client::ResourceLimitMode::Manual, std::numeric_limits<std::uint32_t>::max()};
    ASSERT_TRUE(settings.saveResourceSettings(choice).hasValue());
    EXPECT_THROW(ApplicationContext(false, profile), std::invalid_argument);
}

TEST_F(DesktopCompositionTest, RefusesUnrepresentableLocalRenderLimitBeforeCreatingWindow)
{
    runtime::RuntimeResourceSettings settings(
        std::make_unique<QSettings>(QDir(profile).filePath(QStringLiteral("runtime.ini")), QSettings::IniFormat));
    core::client::RuntimeResourceSettingsChoice choice;
    choice.activeRenders = {core::client::ResourceLimitMode::Manual, std::numeric_limits<std::uint32_t>::max()};
    ASSERT_TRUE(settings.saveResourceSettings(choice).hasValue());
    EXPECT_THROW(ApplicationContext(false, profile), std::invalid_argument);
}

TEST_F(DesktopCompositionTest, OptInRendersLinearRadialNativePixelsAndPersistsOneRecipe)
{
    ASSERT_TRUE(openDesktop(true));
    ASSERT_TRUE(openMaskTool());
    const auto original = toolFrames.back();
    ASSERT_TRUE(original.frameProjection);
    auto& window = context->mainWindow();
    auto* apply = window.findChild<QPushButton*>(QStringLiteral("localMaskApply"));
    ASSERT_NE(apply, nullptr);
    ASSERT_TRUE(startMask(QStringLiteral("localMaskLinear"), QStringLiteral("0.5")));
    apply->click();
    ASSERT_TRUE(awaitDesktop([&] {
        const auto saved = persisted(0);
        return saved && saved->recipe.localMasks.masks.size() == 1;
    }));
    ASSERT_TRUE(startMask(QStringLiteral("localMaskRadial"), QStringLiteral("-0.25")));
    apply->click();
    ASSERT_TRUE(awaitDesktop([&] {
        const auto saved = persisted(0);
        return saved && saved->recipe.localMasks.masks.size() == 2 && !toolFrames.empty() &&
               !toolFrames.back().capturedContext.draftIdentity &&
               toolFrames.back().capturedContext.contentRevision.localMasks.value >=
                   original.capturedContext.contentRevision.localMasks.value + 2;
    }));
    const auto& actual = toolFrames.back();
    EXPECT_EQ(actual.capturedContext.sourceBindingToken, original.capturedContext.sourceBindingToken);
    ASSERT_EQ(actual.frame.width(), original.frame.width());
    ASSERT_EQ(actual.frame.height(), original.frame.height());
    ASSERT_EQ(actual.frame.bytes().size(), original.frame.bytes().size());
    EXPECT_FALSE(std::equal(actual.frame.bytes().begin(), actual.frame.bytes().end(), original.frame.bytes().begin()));
    const auto saved = persisted(0);
    ASSERT_TRUE(saved);
    EXPECT_EQ(saved->recipe.params, initial);
    EXPECT_EQ(saved->recipe.localMasks.masks[0].exposureEv, 0.5F);
    EXPECT_EQ(saved->recipe.localMasks.masks[1].exposureEv, -0.25F);
    auto* pixels = window.findChild<QAction*>(QStringLiteral("previewPixelsAction"));
    auto* view = window.findChild<ui::editor::PreviewWidget*>();
    ASSERT_TRUE(pixels && view && pixels->isEnabled());
    pixels->trigger();
    ASSERT_TRUE(awaitDesktop([&] {
        return view->isSourcePixelProjectionActive() && view->hasSourceDetailPreview() && !detailFrames.empty();
    }));
    ASSERT_TRUE(detailFrames.back().exactParent);
    EXPECT_EQ(detailFrames.back().exactParent->context.role, core::client::PreviewFrameRole::EditableTool);
    EXPECT_DOUBLE_EQ(view->presentationScale(), 1.0 / view->devicePixelRatioF());
    QPointer<ui::mainwindow::MainWindow> guarded(&window);
    ASSERT_TRUE(closeDesktop(window));
    context.reset();
    QCoreApplication::processEvents();
    EXPECT_TRUE(guarded.isNull());
}

TEST_F(DesktopCompositionTest, OwnDraftAppliesBeforePhotoNavigationAndKeepsGlobalGeometry)
{
    ASSERT_TRUE(openDesktop(true));
    ASSERT_TRUE(openMaskTool());
    ASSERT_TRUE(startMask(QStringLiteral("localMaskLinear"), QStringLiteral("0.75")));
    auto& window = context->mainWindow();
    auto* list = window.findChild<ui::catalog::CatalogListWidget*>();
    ASSERT_NE(list, nullptr);
    list->setCurrentRow(1);
    ASSERT_TRUE(awaitDesktop(
        [&] { return !list->selectedPhotos().isEmpty() && list->selectedPhotos().front().id.value == ids[1].value; }));
    const auto saved = persisted(0);
    ASSERT_TRUE(saved);
    ASSERT_EQ(saved->recipe.localMasks.masks.size(), 1U);
    EXPECT_EQ(saved->recipe.localMasks.masks[0].exposureEv, 0.75F);
    EXPECT_EQ(saved->recipe.params, initial);
    ASSERT_TRUE(closeDesktop(window));
}

TEST_F(DesktopCompositionTest, InvalidEvBlocksNavigationAndCloseUntilExplicitCancel)
{
    ASSERT_TRUE(openDesktop(true));
    ASSERT_TRUE(openMaskTool());
    ASSERT_TRUE(startMask(QStringLiteral("localMaskLinear"), QStringLiteral("nan")));
    auto& window = context->mainWindow();
    auto* list = window.findChild<ui::catalog::CatalogListWidget*>();
    auto* cancel = window.findChild<QPushButton*>(QStringLiteral("localMaskCancel"));
    ASSERT_TRUE(list && cancel);
    list->setCurrentRow(1);
    QCoreApplication::processEvents();
    ASSERT_FALSE(list->selectedPhotos().isEmpty());
    EXPECT_EQ(list->selectedPhotos().front().id.value, ids[0].value);
    EXPECT_FALSE(closeDesktop(window));
    EXPECT_TRUE(window.isVisible());
    EXPECT_TRUE(cancel->isEnabled());
    cancel->click();
    const auto saved = persisted(0);
    ASSERT_TRUE(saved);
    EXPECT_TRUE(saved->recipe.localMasks.masks.empty());
    ASSERT_TRUE(closeDesktop(window));
}

TEST_F(DesktopCompositionTest, SaveFailureBlocksCloseAndRetryPreservesCommittedLocalRecipe)
{
    ASSERT_TRUE(openDesktop(true));
    ASSERT_TRUE(openMaskTool());
    const auto before = persisted(0);
    ASSERT_TRUE(before);
    auto observation = core::catalog::CatalogDatabase::open(catalogPath);
    ASSERT_TRUE(observation.hasValue());
    core::catalog::CatalogDevelopRepository reader(*observation.value());
    CatalogWriteFault fault(catalogPath);
    ASSERT_TRUE(fault.setEnabled(true));
    ASSERT_TRUE(startMask(QStringLiteral("localMaskLinear"), QStringLiteral("0.625")));
    auto& window = context->mainWindow();
    EXPECT_FALSE(closeDesktop(window));
    EXPECT_TRUE(window.isVisible());
    const auto rejected = reader.loadRecipeState(ids[0]);
    ASSERT_TRUE(rejected.hasValue() && rejected.value());
    EXPECT_EQ(rejected.value()->revision, before->revision);
    EXPECT_TRUE(rejected.value()->recipe.localMasks.masks.empty());
    auto* apply = window.findChild<QPushButton*>(QStringLiteral("localMaskApply"));
    auto* save = window.findChild<QAction*>(QStringLiteral("saveDevelopAction"));
    ASSERT_TRUE(apply && save);
    EXPECT_FALSE(apply->isEnabled());
    ASSERT_TRUE(fault.setEnabled(false));
    ASSERT_TRUE(save->isEnabled());
    save->trigger();
    ASSERT_TRUE(awaitDesktop([&] {
        const auto result = persisted(0);
        return result && result->recipe.localMasks.masks.size() == 1;
    }));
    const auto saved = persisted(0);
    ASSERT_TRUE(saved);
    EXPECT_EQ(saved->recipe.params, initial);
    EXPECT_EQ(saved->recipe.localMasks.masks[0].exposureEv, 0.625F);
    EXPECT_EQ(saved->revision, before->revision + 1);
    ASSERT_TRUE(closeDesktop(window));
}

TEST_F(DesktopCompositionTest, LocalExportUsesCommittedRecipeAndLeavesActiveDraftUnchanged)
{
    ASSERT_TRUE(openDesktop(true));
    ASSERT_TRUE(openMaskTool());
    ASSERT_TRUE(startMask(QStringLiteral("localMaskLinear"), QStringLiteral("0.5")));
    auto& window = context->mainWindow();
    auto* apply = window.findChild<QPushButton*>(QStringLiteral("localMaskApply"));
    auto* cancel = window.findChild<QPushButton*>(QStringLiteral("localMaskCancel"));
    ASSERT_TRUE(apply && cancel);
    apply->click();
    ASSERT_TRUE(awaitDesktop([&] {
        const auto result = persisted(0);
        return result && result->recipe.localMasks.masks.size() == 1;
    }));
    const QImage committed = exportPng(directory.filePath(QStringLiteral("committed.png")));
    ASSERT_FALSE(committed.isNull());
    ASSERT_FALSE(toolFrames.empty());
    const auto committedTool = toolFrames.back();
    ASSERT_TRUE(startMask(QStringLiteral("localMaskRadial"), QStringLiteral("2.0")));
    auto* exposure = window.findChild<QLineEdit*>(QStringLiteral("localMaskExposure"));
    ASSERT_NE(exposure, nullptr);
    ASSERT_TRUE(QMetaObject::invokeMethod(exposure, "editingFinished", Qt::DirectConnection));
    ASSERT_TRUE(awaitDesktop([&] {
        return toolFrames.back().capturedContext.draftIdentity &&
               toolFrames.back().frame.bytes().size() == committedTool.frame.bytes().size() &&
               !std::equal(toolFrames.back().frame.bytes().begin(),
                           toolFrames.back().frame.bytes().end(),
                           committedTool.frame.bytes().begin());
    }));
    const QImage withDraft = exportPng(directory.filePath(QStringLiteral("with-active-draft.png")));
    ASSERT_FALSE(withDraft.isNull());
    EXPECT_EQ(withDraft.convertToFormat(QImage::Format_RGBA8888), committed.convertToFormat(QImage::Format_RGBA8888));
    EXPECT_EQ(withDraft.colorSpace(), committed.colorSpace());
    EXPECT_TRUE(apply->isEnabled());
    const auto saved = persisted(0);
    ASSERT_TRUE(saved);
    ASSERT_EQ(saved->recipe.localMasks.masks.size(), 1U);
    EXPECT_EQ(saved->recipe.localMasks.masks[0].exposureEv, 0.5F);
    cancel->click();
    ASSERT_TRUE(closeDesktop(window));
}

}  // namespace
}  // namespace flexraw::app
