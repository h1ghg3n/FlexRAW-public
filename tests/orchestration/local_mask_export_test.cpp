#include <algorithm>
#include <array>
#include <chrono>
#include <future>
#include <thread>

#include <QColorSpace>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QTemporaryDir>

#include <gtest/gtest.h>

#include "catalog_database.h"
#include "catalog_develop_repository.h"
#include "catalog_photo_repository.h"
#include "compute_permit_pool.h"
#include "export_pipeline.h"
#include "preview_pipeline.h"
#include "preview_source_binding.h"
#include "raw_file_reader.h"
#include "test_application.h"
#include "test_path_identity_service.h"

namespace flexraw::core::orchestration
{
namespace
{

class LocalMaskExportTest : public ::testing::Test
{
protected:
    // 목적: 실제 Catalog/hash/source와 저장된 full recipe를 구성
    // 입력: 없음
    // 출력: immutable preparation과 native 출력 검증 fixture
    void SetUp() override
    {
        (void)test::application();
        ASSERT_TRUE(directory.isValid());
        ASSERT_TRUE(QDir(directory.path()).mkdir(QStringLiteral("input")));
        ASSERT_TRUE(QDir(directory.path()).mkdir(QStringLiteral("output")));
        path = directory.filePath(QStringLiteral("input/source.png"));
        catalogPath = directory.filePath(QStringLiteral("library.db"));
        QImage source(31, 23, QImage::Format_RGBA8888);
        source.setColorSpace(QColorSpace(QColorSpace::SRgb));
        for (int y = 0; y < source.height(); ++y)
        {
            for (int x = 0; x < source.width(); ++x)
            {
                source.setPixelColor(x, y, QColor(20 + x * 3, 35 + y * 4, 40 + x + y));
            }
        }
        ASSERT_TRUE(source.save(path, "PNG"));
        QFile file(path);
        ASSERT_TRUE(file.open(QIODevice::ReadOnly));
        QFileInfo info(path);
        fingerprint = {info.size(),
                       info.lastModified().toMSecsSinceEpoch(),
                       QCryptographicHash::hash(file.readAll(), QCryptographicHash::Sha256)};
        auto opened = catalog::CatalogDatabase::open(catalogPath);
        ASSERT_TRUE(opened.hasValue());
        database = std::move(opened.value());
        catalog::CatalogPhotoRepository photos(*database);
        descriptor = {path, QStringLiteral("png"), QStringLiteral("source.png"), types::SupportedFileKind::RasterImage};
        ASSERT_TRUE(photos.upsert({{descriptor, types::FileScanStatus::Ready}}).hasValue());
        const auto found = photos.findBySourcePath(path);
        ASSERT_TRUE(found.hasValue());
        ASSERT_TRUE(found.value());
        photoId = found.value()->id;
        ASSERT_TRUE(photos.establishSourceFingerprint(photoId, fingerprint).hasValue());
        types::LocalMaskSourceBasis basis{info.size(), info.lastModified().toMSecsSinceEpoch(), {}, 31, 23, 1};
        basis.sha256.emplace();
        std::copy_n(reinterpret_cast<const std::uint8_t*>(fingerprint.sha256.constData()), 32, basis.sha256->begin());
        recipe.localMasks.sourceBasis = basis;
        types::LocalMaskId id;
        id.bytes.back() = 1;
        recipe.localMasks.masks.push_back({id, true, types::LinearGradientMask{{0.0, 0.2}, {0.9, 0.8}, false}, 1.0F});
        catalog::CatalogDevelopRepository repository(*database);
        ASSERT_TRUE(repository.saveRecipeState(photoId, recipe, 0).hasValue());
    }

    // 목적: 고정 source와 Catalog를 참조하는 독립 file request 생성
    // 입력: 출력 filename
    // 출력: legacy/global override가 없는 요청
    ExportFileRequest request(const QString& name = QStringLiteral("result.png")) const
    {
        ExportFileRequest value{descriptor, directory.filePath(QStringLiteral("output/") + name), catalogPath, {}, {}};
        value.options.format = export_::RasterExportFormat::Png;
        value.options.includeMetadata = false;
        return value;
    }

    QTemporaryDir directory;
    QString path;
    QString catalogPath;
    types::FileDescriptor descriptor;
    types::PhotoId photoId;
    types::SourceFingerprint fingerprint;
    types::DevelopRecipe recipe;
    catalog::CatalogDatabasePtr database;
    FileExportPipeline pipeline{flexraw::test::testPathIdentityService()};
    types::CancellationSource cancellation;
};

// 목적: 실제 pipeline이 decode 뒤 공유 budget 대기에 도달하는지 확인
// 입력: pool과 대기할 workload 종류
// 출력: 제한 시간 안에 해당 waiter를 관측했으면 true
bool awaitComputeWaiter(const ComputePermitPool& pool, ComputeWorkload workload)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (std::chrono::steady_clock::now() < deadline)
    {
        const auto state = pool.snapshot();
        if (workload == ComputeWorkload::Preview ? state.waitingPreviewAcquisitions > 0
                                                 : state.waitingLocalExportAcquisitions > 0)
            return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return false;
}

TEST_F(LocalMaskExportTest, SharedBudgetGatesMaskedAndUnmaskedComputeWithoutChangingPixels)
{
    for (const bool masked : {false, true})
    {
        auto baseline = request(QStringLiteral("baseline-%1.png").arg(masked));
        baseline.recipeOverride = recipe;
        if (!masked)
            baseline.recipeOverride->localMasks = {};
        const auto unshared = pipeline.prepare(ExportRequest{baseline}, cancellation.token());
        ASSERT_TRUE(unshared.hasValue());
        ASSERT_TRUE(pipeline.executeItem(unshared.value().items.front(), cancellation.token()).succeeded);
        const QImage expected(baseline.outputPath);
        ASSERT_FALSE(expected.isNull());

        ComputePermitPool pool(1, true);
        FileExportPipeline shared(flexraw::test::testPathIdentityService(), &pool);
        auto value = baseline;
        value.outputPath = directory.filePath(QStringLiteral("output/shared-%1.png").arg(masked));
        const auto prepared = shared.prepare(ExportRequest{value}, cancellation.token());
        ASSERT_TRUE(prepared.hasValue());
        auto blocker = pool.acquireUpTo(1, 1, cancellation.token(), ComputeWorkload::Preview);
        types::CancellationSource cancelled;
        auto running = std::async(
            std::launch::async, [&] { return shared.executeItem(prepared.value().items.front(), cancelled.token()); });
        if (!awaitComputeWaiter(pool, ComputeWorkload::LocalExport))
        {
            pool.close();
            FAIL() << "File Export did not enter shared compute acquisition.";
        }
        EXPECT_FALSE(QFileInfo::exists(value.outputPath));
        EXPECT_EQ(1, pool.snapshot().previewPermitsInUse);
        cancelled.requestCancellation();
        ASSERT_EQ(std::future_status::ready, running.wait_for(std::chrono::seconds(3)));
        const auto result = running.get();
        EXPECT_FALSE(result.succeeded);
        EXPECT_EQ(types::ErrorCode::Cancelled, result.error.code);
        EXPECT_FALSE(QFileInfo::exists(value.outputPath));
        EXPECT_EQ(1, pool.snapshot().permitsInUse);
        blocker.reset();
        ASSERT_TRUE(shared.executeItem(prepared.value().items.front(), cancellation.token()).succeeded);
        EXPECT_EQ(0, pool.snapshot().permitsInUse);
        EXPECT_EQ(1, pool.snapshot().permitHighWater);
        EXPECT_EQ(expected.convertToFormat(QImage::Format_RGBA8888),
                  QImage(value.outputPath).convertToFormat(QImage::Format_RGBA8888));
    }
}

TEST_F(LocalMaskExportTest, ActualPreviewAndExportWaitOnOneBudgetAndBothFinish)
{
    ComputePermitPool pool(1, true);
    FileExportPipeline shared(flexraw::test::testPathIdentityService(), &pool);
    FilePreviewPipeline preview(directory.filePath("shared-cache"), pool);
    const auto value = request("shared-output.png");
    const auto prepared = shared.prepare(ExportRequest{value}, cancellation.token());
    ASSERT_TRUE(prepared.hasValue());
    PreviewRequest previewRequest{{{}, path, 1}, descriptor, {31, 31}, recipe.params, 1};
    previewRequest.localMasks = recipe.localMasks;
    previewRequest.sourceReadContext = PreviewSourceReadContext{
        1, QStringLiteral("shared-proof"), path, preview::capturePreviewSourceBinding(path, fingerprint)};
    auto blocker = pool.acquireUpTo(1, 1, cancellation.token());
    auto p = std::async(std::launch::async,
                        [&] { return preview.render(previewRequest, PreviewTier::Standard, cancellation.token()); });
    auto e = std::async(std::launch::async,
                        [&] { return shared.executeItem(prepared.value().items.front(), cancellation.token()); });
    if (!awaitComputeWaiter(pool, ComputeWorkload::Preview) || !awaitComputeWaiter(pool, ComputeWorkload::LocalExport))
    {
        pool.close();
        FAIL() << "Actual consumers did not share a budget.";
    }
    blocker.reset();
    if (p.wait_for(std::chrono::seconds(3)) != std::future_status::ready ||
        e.wait_for(std::chrono::seconds(3)) != std::future_status::ready)
    {
        pool.close();
        FAIL() << "Actual consumers did not finish.";
    }
    const auto pixels = p.get();
    ASSERT_TRUE(pixels.hasValue());
    ASSERT_TRUE(e.get().succeeded);
    EXPECT_EQ(1, pool.snapshot().permitHighWater);
    EXPECT_EQ(0, pool.snapshot().permitsInUse);
    const QImage output(value.outputPath);
    ASSERT_EQ(pixels.value().image.size(), output.size());
    EXPECT_EQ(output.colorSpace(), QColorSpace(QColorSpace::SRgb));
    for (int y = 0; y < output.height(); ++y)
        for (int x = 0; x < output.width(); ++x)
            EXPECT_EQ(pixels.value().image.pixel(x, y), output.pixel(x, y));
}

TEST_F(LocalMaskExportTest, PreparationOwnsCatalogRecipeAcrossLaterSave)
{
    const auto prepared = pipeline.prepare(ExportRequest{request()}, cancellation.token());
    ASSERT_TRUE(prepared.hasValue());
    const auto& item = prepared.value().items.front();
    ASSERT_FALSE(item.preparationError);
    ASSERT_TRUE(item.request.recipeOverride);
    EXPECT_EQ(*item.request.recipeOverride, recipe);
    ASSERT_TRUE(item.sourceBinding);
    auto changed = recipe;
    changed.localMasks.masks.front().exposureEv = -1.5F;
    catalog::CatalogDevelopRepository repository(*database);
    ASSERT_TRUE(repository.saveRecipeState(photoId, changed, 1).hasValue());
    EXPECT_EQ(*item.request.recipeOverride, recipe);
    EXPECT_TRUE(pipeline.executeItem(item, cancellation.token()).succeeded);
}

TEST_F(LocalMaskExportTest, ExplicitEmptyOverridesStoredMasksAndGlobalPatchPreservesThem)
{
    auto value = request();
    value.recipeOverride = types::DevelopRecipe{};
    auto prepared = pipeline.prepare(ExportRequest{value}, cancellation.token());
    ASSERT_TRUE(prepared.hasValue());
    ASSERT_FALSE(prepared.value().items.front().preparationError);
    EXPECT_TRUE(prepared.value().items.front().request.recipeOverride->localMasks.masks.empty());
    value.recipeOverride.reset();
    value.developParams = types::DevelopParams{};
    value.developParams->exposureEv = 0.5F;
    prepared = pipeline.prepare(ExportRequest{value}, cancellation.token());
    ASSERT_TRUE(prepared.hasValue());
    ASSERT_FALSE(prepared.value().items.front().preparationError);
    const auto& resolved = *prepared.value().items.front().request.recipeOverride;
    EXPECT_EQ(resolved.localMasks, recipe.localMasks);
    EXPECT_FLOAT_EQ(resolved.params.exposureEv, 0.5F);
}

TEST_F(LocalMaskExportTest, RejectsConflictingOverridesAndUnboundNonemptyDocument)
{
    auto value = request();
    value.recipeOverride = recipe;
    value.developParams = recipe.params;
    auto prepared = pipeline.prepare(ExportRequest{value}, cancellation.token());
    ASSERT_TRUE(prepared.hasValue());
    ASSERT_TRUE(prepared.value().items.front().preparationError);
    EXPECT_EQ(prepared.value().items.front().preparationError->code, types::ErrorCode::InvalidArgument);
    value.developParams.reset();
    value.catalogPath.clear();
    prepared = pipeline.prepare(ExportRequest{value}, cancellation.token());
    ASSERT_TRUE(prepared.hasValue());
    ASSERT_TRUE(prepared.value().items.front().preparationError);
    EXPECT_EQ(prepared.value().items.front().preparationError->code, types::ErrorCode::Conflict);
    EXPECT_FALSE(QFileInfo::exists(value.outputPath));
}

TEST_F(LocalMaskExportTest, FolderBatchAndItemListResolveUndisplayedRasterRecipe)
{
    ExportBatchRequest batch{directory.filePath(QStringLiteral("input")),
                             directory.filePath(QStringLiteral("output")),
                             catalogPath,
                             {},
                             1,
                             request().options};
    const auto prepared = pipeline.prepare(ExportRequest{batch}, cancellation.token());
    ASSERT_TRUE(prepared.hasValue());
    ASSERT_EQ(prepared.value().items.size(), 1);
    ASSERT_FALSE(prepared.value().items.front().preparationError);
    EXPECT_EQ(*prepared.value().items.front().request.recipeOverride, recipe);
    ExportItemListRequest list{{request()}};
    const auto selected = pipeline.prepare(ExportRequest{list}, cancellation.token());
    ASSERT_TRUE(selected.hasValue());
    ASSERT_FALSE(selected.value().items.front().preparationError);
    EXPECT_EQ(*selected.value().items.front().request.recipeOverride, recipe);
}

TEST_F(LocalMaskExportTest, NativeExportMatchesPreviewAndKeepsOutputColorResizeOptions)
{
    auto value = request();
    value.recipeOverride = recipe;
    value.recipeOverride->params.rightAngleRotation = types::RightAngleRotation::Clockwise90;
    value.recipeOverride->params.crop = {0.1, 0.2, 0.7, 0.6};
    PreviewRequest previewRequest{{{}, path, 1}, descriptor, {31, 31}, value.recipeOverride->params, 1};
    previewRequest.localMasks = recipe.localMasks;
    previewRequest.sourceReadContext = PreviewSourceReadContext{
        1, QStringLiteral("export-parity"), path, preview::capturePreviewSourceBinding(path, fingerprint)};
    ComputePermitPool permits(1);
    FilePreviewPipeline previews(directory.filePath(QStringLiteral("cache")), permits);
    types::CancellationSource previewCancellation;
    const auto previewResult = previews.render(previewRequest, PreviewTier::Standard, previewCancellation.token());
    ASSERT_TRUE(previewResult.hasValue());
    const std::array formats{
        export_::RasterExportFormat::Png, export_::RasterExportFormat::Tiff, export_::RasterExportFormat::Jpeg};
    for (const auto format : formats)
    {
        value.options.format = format;
        value.options.jpegQuality = 100;
        value.outputPath = directory.filePath(QStringLiteral("output/format-%1.out").arg(static_cast<int>(format)));
        const auto prepared = pipeline.prepare(ExportRequest{value}, cancellation.token());
        ASSERT_TRUE(prepared.hasValue());
        const auto result = pipeline.executeItem(prepared.value().items.front(), cancellation.token());
        ASSERT_TRUE(result.succeeded) << result.error.message.toStdString();
        QImage output(value.outputPath);
        ASSERT_FALSE(output.isNull());
        EXPECT_EQ(output.size(), previewResult.value().image.size());
        if (format != export_::RasterExportFormat::Jpeg)
        {
            for (int y = 0; y < output.height(); ++y)
            {
                for (int x = 0; x < output.width(); ++x)
                {
                    ASSERT_EQ(output.pixelColor(x, y), previewResult.value().image.pixelColor(x, y)) << x << "," << y;
                }
            }
        }
        value.options.maximumDimension = 9;
        value.options.outputColorSpace = export_::RasterOutputColorSpace::DisplayP3;
        const auto resized = pipeline.prepare(ExportRequest{value}, cancellation.token());
        ASSERT_TRUE(resized.hasValue());
        ASSERT_TRUE(pipeline.executeItem(resized.value().items.front(), cancellation.token()).succeeded);
        QImage small(value.outputPath);
        const auto expectedSize = previewResult.value()
                                      .image
                                      .scaled(previewResult.value().image.size().scaled(9, 9, Qt::KeepAspectRatio),
                                              Qt::KeepAspectRatio,
                                              Qt::SmoothTransformation)
                                      .size();
        EXPECT_EQ(small.size(), expectedSize);
        EXPECT_EQ(small.colorSpace(), QColorSpace(QColorSpace::DisplayP3));
        value.options.maximumDimension = 0;
        value.options.outputColorSpace = export_::RasterOutputColorSpace::Srgb;
    }
}

TEST_F(LocalMaskExportTest, SourceReplacementBasisMismatchAndCancellationDoNotPublish)
{
    auto value = request();
    value.recipeOverride = recipe;
    value.recipeOverride->localMasks.sourceBasis->width++;
    auto prepared = pipeline.prepare(ExportRequest{value}, cancellation.token());
    ASSERT_TRUE(prepared.hasValue());
    EXPECT_FALSE(pipeline.executeItem(prepared.value().items.front(), cancellation.token()).succeeded);
    EXPECT_FALSE(QFileInfo::exists(value.outputPath));
    value.recipeOverride = recipe;
    prepared = pipeline.prepare(ExportRequest{value}, cancellation.token());
    ASSERT_TRUE(prepared.hasValue());
    QFile source(path);
    ASSERT_TRUE(source.open(QIODevice::Append));
    ASSERT_EQ(source.write("changed"), 7);
    source.close();
    const auto replaced = pipeline.executeItem(prepared.value().items.front(), cancellation.token());
    EXPECT_FALSE(replaced.succeeded);
    EXPECT_EQ(replaced.error.code, types::ErrorCode::Conflict);
    EXPECT_FALSE(QFileInfo::exists(value.outputPath));
    cancellation.requestCancellation();
    EXPECT_FALSE(pipeline.executeItem(prepared.value().items.front(), cancellation.token()).succeeded);
    EXPECT_FALSE(QFileInfo::exists(value.outputPath));
}

TEST_F(LocalMaskExportTest, ConsistentButWrongExpectedHashCannotAuthorizeSourcePixels)
{
    auto prepared = pipeline.prepare(ExportRequest{request()}, cancellation.token());
    ASSERT_TRUE(prepared.hasValue());
    auto& item = prepared.value().items.front();
    ASSERT_FALSE(item.preparationError);
    ASSERT_TRUE(item.sourceBinding);
    const auto first = static_cast<std::uint8_t>(item.sourceBinding->fingerprint.sha256[0]) ^ 1U;
    item.sourceBinding->fingerprint.sha256[0] = static_cast<char>(first);
    item.request.recipeOverride->localMasks.sourceBasis->sha256->front() = static_cast<std::uint8_t>(first);
    const auto result = pipeline.executeItem(item, cancellation.token());
    EXPECT_FALSE(result.succeeded);
    EXPECT_EQ(result.error.code, types::ErrorCode::Conflict);
    EXPECT_FALSE(QFileInfo::exists(item.request.outputPath));
}

TEST_F(LocalMaskExportTest, ExplicitEmptyRecipeActuallyProducesUnmaskedPixels)
{
    auto value = request();
    value.recipeOverride = types::DevelopRecipe{};
    const auto result = pipeline.execute(ExportRequest{value}, cancellation.token(), {});
    ASSERT_TRUE(result.hasValue());
    ASSERT_EQ(result.value().succeededCount, 1);
    const QImage output(value.outputPath);
    const QImage source(path);
    ASSERT_EQ(output.size(), source.size());
    for (int y = 0; y < source.height(); ++y)
    {
        for (int x = 0; x < source.width(); ++x)
        {
            ASSERT_EQ(output.pixelColor(x, y), source.pixelColor(x, y));
        }
    }
}

TEST(LocalMaskRawExportTest, ProcessesExternalBoundRawIntoThreeExistingFormats)
{
    const auto inputPath = qEnvironmentVariable("FLEXRAW_TEST_RAW");
    if (inputPath.isEmpty())
    {
        GTEST_SKIP() << "Set FLEXRAW_TEST_RAW to an actual read-only RAW fixture.";
    }
    const auto path = QFileInfo(inputPath).absoluteFilePath();
    (void)test::application();
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    types::CancellationSource cancellation;
    QFile file(path);
    ASSERT_TRUE(file.open(QIODevice::ReadOnly));
    QCryptographicHash hash(QCryptographicHash::Sha256);
    ASSERT_TRUE(hash.addData(&file));
    file.close();
    const QFileInfo info(path);
    const types::SourceFingerprint fingerprint{info.size(), info.lastModified().toMSecsSinceEpoch(), hash.result()};
    types::DevelopRecipe recipe;
    {
        const auto decoded = raw::decodeRawPreviewImage(path);
        ASSERT_TRUE(decoded.hasValue());
        const auto proof = raw::resolveRawSourceGeometry(decoded.value().raster);
        ASSERT_TRUE(proof);
        types::LocalMaskSourceBasis basis{info.size(),
                                          info.lastModified().toMSecsSinceEpoch(),
                                          {},
                                          proof->width,
                                          proof->height,
                                          proof->sourceOrientation};
        basis.sha256.emplace();
        std::copy_n(reinterpret_cast<const std::uint8_t*>(fingerprint.sha256.constData()), 32, basis.sha256->begin());
        recipe.localMasks.sourceBasis = basis;
    }
    types::LocalMaskId id;
    id.bytes.back() = 1;
    recipe.localMasks.masks.push_back({id, true, types::LinearGradientMask{{-0.1, 0.2}, {0.8, 0.9}, false}, 0.75F});
    id.bytes.back() = 2;
    recipe.localMasks.masks.push_back(
        {id, true, types::RadialGradientMask{{0.4, 0.6}, 0.3, 0.2, 0.5, 0.6, false}, -0.2F});
    recipe.params.rightAngleRotation = types::RightAngleRotation::Clockwise90;
    recipe.params.crop = {0.1, 0.15, 0.8, 0.75};
    const auto catalogPath = directory.filePath(QStringLiteral("raw.db"));
    auto opened = catalog::CatalogDatabase::open(catalogPath);
    ASSERT_TRUE(opened.hasValue());
    catalog::CatalogPhotoRepository photos(*opened.value());
    const auto descriptor = types::makeFileDescriptor(info, types::SupportedFileKind::Raw);
    ASSERT_TRUE(photos.upsert({{descriptor, types::FileScanStatus::Ready}}).hasValue());
    const auto found = photos.findBySourcePath(path);
    ASSERT_TRUE(found.hasValue());
    ASSERT_TRUE(found.value());
    ASSERT_TRUE(photos.establishSourceFingerprint(found.value()->id, fingerprint).hasValue());
    catalog::CatalogDevelopRepository repository(*opened.value());
    ASSERT_TRUE(repository.saveRecipeState(found.value()->id, recipe, 0).hasValue());
    ComputePermitPool sharedPermits(2, true);
    FileExportPipeline pipeline(flexraw::test::testPathIdentityService(), &sharedPermits);
    for (const auto format :
         {export_::RasterExportFormat::Png, export_::RasterExportFormat::Jpeg, export_::RasterExportFormat::Tiff})
    {
        ExportFileRequest request{descriptor,
                                  directory.filePath(QStringLiteral("masked-%1.out").arg(static_cast<int>(format))),
                                  catalogPath,
                                  {},
                                  {}};
        request.options.format = format;
        request.options.maximumDimension = 640;
        const auto prepared = pipeline.prepare(ExportRequest{request}, cancellation.token());
        ASSERT_TRUE(prepared.hasValue());
        ASSERT_FALSE(prepared.value().items.front().preparationError);
        const auto result = pipeline.executeItem(prepared.value().items.front(), cancellation.token());
        ASSERT_TRUE(result.succeeded) << result.error.message.toStdString();
        const QImage masked(request.outputPath);
        ASSERT_FALSE(masked.isNull());
        EXPECT_LE(std::max(masked.width(), masked.height()), 640);
        EXPECT_GT(std::min(masked.width(), masked.height()), 0);
        EXPECT_EQ(masked.colorSpace(), QColorSpace(QColorSpace::SRgb));
        request.recipeOverride = types::DevelopRecipe{recipe.params, {}};
        request.outputPath = directory.filePath(QStringLiteral("control-%1.out").arg(static_cast<int>(format)));
        const auto control = pipeline.execute(ExportRequest{request}, cancellation.token(), {});
        ASSERT_TRUE(control.hasValue());
        ASSERT_EQ(control.value().succeededCount, 1);
        const QImage unmasked(request.outputPath);
        ASSERT_EQ(masked.size(), unmasked.size());
        EXPECT_NE(masked, unmasked);
        EXPECT_EQ(0, sharedPermits.snapshot().permitsInUse);
        EXPECT_EQ(1, sharedPermits.snapshot().permitHighWater);
    }
}

}  // namespace
}  // namespace flexraw::core::orchestration
