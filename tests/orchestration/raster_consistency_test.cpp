#include <algorithm>
#include <cstdint>
#include <optional>

#include <QBuffer>
#include <QColorSpace>
#include <QCryptographicHash>
#include <QDataStream>
#include <QFile>
#include <QFileInfo>
#include <QImageReader>
#include <QTemporaryDir>

#include <gtest/gtest.h>

#include "catalog_database.h"
#include "catalog_photo_repository.h"
#include "compute_permit_pool.h"
#include "export_pipeline.h"
#include "geometry_processing.h"
#include "preview_pipeline.h"
#include "preview_source_binding.h"
#include "raster_source_qt_adapter.h"
#include "test_application.h"
#include "test_path_identity_service.h"

namespace flexraw::core::orchestration
{
namespace
{

// 목적: 실제 JPEG decoder용 asymmetric encoded pixels에 EXIF 방향만 추가
// 입력: output 경로와 EXIF 1–8 값
// 출력: orientation을 적용하지 않은 독립 reference raster
QImage writeConsistencyJpeg(const QString& path, std::uint16_t orientation)
{
    QImage image(101, 73, QImage::Format_RGB888);
    for (int y = 0; y < image.height(); ++y)
        for (int x = 0; x < image.width(); ++x)
            image.setPixelColor(x, y, QColor((x * 3 + y) % 256, (x + y * 2) % 256, (x * 2 + y * 3) % 256));
    QBuffer buffer;
    if (!buffer.open(QIODevice::WriteOnly) || !image.save(&buffer, "JPEG", 100))
        return {};
    QByteArray exif("Exif\0\0", 6);
    QDataStream tiff(&exif, QIODevice::Append);
    tiff.setByteOrder(QDataStream::LittleEndian);
    tiff.writeRawData("II", 2);
    tiff << quint16(42) << quint32(8) << quint16(1) << quint16(0x0112) << quint16(3) << quint32(1)
         << quint16(orientation) << quint16(0) << quint32(0);
    QByteArray segment;
    QDataStream marker(&segment, QIODevice::WriteOnly);
    marker.setByteOrder(QDataStream::BigEndian);
    marker << quint16(0xffe1) << quint16(exif.size() + 2);
    segment += exif;
    const auto bytes = buffer.data().first(2) + segment + buffer.data().sliced(2);
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size())
        return {};
    file.close();
    QImageReader reader(path);
    reader.setAutoTransform(false);
    auto decoded = reader.read();
    decoded.setColorSpace(QColorSpace(QColorSpace::SRgb));
    return decoded;
}

// 목적: production decoder/Qt transformation을 재사용하지 않고 EXIF pixel 위치를 계산
// 입력: encoded reference와 EXIF 방향
// 출력: source-oriented working raster
QImage orientReference(const QImage& input, int orientation)
{
    const bool swapped = orientation >= 5;
    QImage output(
        swapped ? input.height() : input.width(), swapped ? input.width() : input.height(), QImage::Format_RGBA8888);
    output.setColorSpace(input.colorSpace());
    for (int y = 0; y < input.height(); ++y)
        for (int x = 0; x < input.width(); ++x)
        {
            int dx = x;
            int dy = y;
            switch (orientation)
            {
            case 2:
                dx = input.width() - 1 - x;
                break;
            case 3:
                dx = input.width() - 1 - x;
                dy = input.height() - 1 - y;
                break;
            case 4:
                dy = input.height() - 1 - y;
                break;
            case 5:
                dx = y;
                dy = x;
                break;
            case 6:
                dx = input.height() - 1 - y;
                dy = x;
                break;
            case 7:
                dx = input.height() - 1 - y;
                dy = input.width() - 1 - x;
                break;
            case 8:
                dx = y;
                dy = input.width() - 1 - x;
                break;
            default:
                break;
            }
            output.setPixelColor(dx, dy, input.pixelColor(x, y));
        }
    return output;
}

// 목적: storage format 대신 logical RGBA와 working profile을 비교
// 입력: actual/expected image
// 출력: 크기/profile/pixel 일치 assertion
void expectConsistencyPixels(const QImage& actual, const QImage& expected)
{
    ASSERT_EQ(actual.size(), expected.size());
    EXPECT_EQ(actual.colorSpace(), expected.colorSpace());
    EXPECT_EQ(actual.convertToFormat(QImage::Format_RGBA8888), expected.convertToFormat(QImage::Format_RGBA8888));
}

class RasterConsistencyTest : public ::testing::TestWithParam<int>
{};

// 목적: 실제 파일의 hash/basis를 가진 enabled analytic mask 요청 구성
// 입력: source path, global geometry, 검증할 orientation/full geometry
// 출력: 독립 source binding이 있는 요청 또는 read 실패
std::optional<PreviewRequest> maskedConsistencyRequest(const QString& path,
                                                       const types::DevelopParams& params,
                                                       std::uint8_t orientation,
                                                       QSize full)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return std::nullopt;
    const QFileInfo info(path);
    const types::SourceFingerprint fingerprint{info.size(),
                                               info.lastModified().toMSecsSinceEpoch(),
                                               QCryptographicHash::hash(file.readAll(), QCryptographicHash::Sha256)};
    const auto binding = preview::capturePreviewSourceBinding(path, fingerprint);
    if (!binding)
        return std::nullopt;
    PreviewRequest request{{{}, path, 1},
                           {path, info.suffix(), info.fileName(), types::SupportedFileKind::RasterImage},
                           {200, 200},
                           params,
                           1};
    request.sourceReadContext = PreviewSourceReadContext{1, QStringLiteral("enabled-mask"), path, binding};
    types::LocalMaskSourceBasis basis{fingerprint.sizeBytes,
                                      fingerprint.modifiedAtMs,
                                      {},
                                      static_cast<std::uint32_t>(full.width()),
                                      static_cast<std::uint32_t>(full.height()),
                                      orientation};
    basis.sha256.emplace();
    std::copy_n(reinterpret_cast<const std::uint8_t*>(fingerprint.sha256.constData()), 32, basis.sha256->begin());
    types::LocalMaskId linear;
    types::LocalMaskId radial;
    linear.bytes.back() = 1;
    radial.bytes.back() = 2;
    request.localMasks = {basis,
                          {{linear, true, types::LinearGradientMask{{0.15, 0.2}, {0.9, 0.8}, false}, 0.8F},
                           {radial, true, types::RadialGradientMask{{0.3, 0.6}, 0.2, 0.4, 0.3, 0.5, false}, -0.4F}}};
    return request;
}

// 목적: Local Export가 실제 Catalog source binding을 재조회하도록 임시 저장소 준비
// 입력: bound 요청과 새 Catalog 경로
// 출력: 등록/fingerprint 기록 성공 여부
bool registerConsistencySource(const PreviewRequest& request, const QString& catalogPath)
{
    auto database = catalog::CatalogDatabase::open(catalogPath);
    if (database.hasError())
        return false;
    catalog::CatalogPhotoRepository photos(*database.value());
    if (photos.upsert({{request.source, types::FileScanStatus::Ready}}).hasError())
        return false;
    const auto photo = photos.findBySourcePath(request.source.path);
    return photo.hasValue() && photo.value() &&
           photos.establishSourceFingerprint(photo.value()->id, request.sourceReadContext->binding->fingerprint)
               .hasValue();
}

TEST_P(RasterConsistencyTest, EnabledMasksMatchPhysicallyOrientedReferenceAcrossConsumers)
{
    (void)test::application();
    QTemporaryDir directory;
    const int orientation = (GetParam() - 1) % 8 + 1;
    const auto path = directory.filePath(QStringLiteral("oriented.jpg"));
    const auto encoded = writeConsistencyJpeg(path, orientation);
    ASSERT_FALSE(encoded.isNull());
    const auto oriented = orientReference(encoded, orientation);
    const auto referencePath = directory.filePath(QStringLiteral("reference.png"));
    ASSERT_TRUE(oriented.save(referencePath));
    types::DevelopParams params;
    if (GetParam() > 8)
    {
        params.rightAngleRotation = types::RightAngleRotation::Clockwise90;
        params.crop = {0.13, 0.21, 0.83, 0.91};
    }
    const auto actual = maskedConsistencyRequest(path, params, static_cast<std::uint8_t>(orientation), oriented.size());
    const auto reference = maskedConsistencyRequest(referencePath, params, 1, oriented.size());
    ASSERT_TRUE(actual && reference);
    ComputePermitPool permits(1);
    FilePreviewPipeline pipeline(directory.filePath(QStringLiteral("cache")), permits);
    FileExportPipeline exporter(flexraw::test::testPathIdentityService());
    const types::CancellationSource cancellation;
    for (const bool tool : {false, true})
    {
        auto a = *actual;
        auto b = *reference;
        if (tool)
        {
            a.params.crop = b.params.crop = {};
            a.role = b.role = client::PreviewFrameRole::EditableTool;
        }
        const auto frame = pipeline.render(a, PreviewTier::Standard, cancellation.token());
        const auto expected = pipeline.render(b, PreviewTier::Standard, cancellation.token());
        ASSERT_TRUE(frame.hasValue() && expected.hasValue());
        expectConsistencyPixels(frame.value().image, expected.value().image);
        auto empty = a;
        empty.localMasks = {};
        const auto control = pipeline.render(empty, PreviewTier::Standard, cancellation.token());
        ASSERT_TRUE(control.hasValue());
        EXPECT_NE(frame.value().image.convertToFormat(QImage::Format_RGBA8888),
                  control.value().image.convertToFormat(QImage::Format_RGBA8888));
        const auto region = PreviewDetailRegion{static_cast<std::uint32_t>(frame.value().image.width() - 7),
                                                static_cast<std::uint32_t>(frame.value().image.height() - 9),
                                                7,
                                                9};
        a.role = b.role = client::PreviewFrameRole::Detail;
        a.detailRegion = b.detailRegion = region;
        const auto detail = pipeline.render(a, PreviewTier::Standard, cancellation.token());
        const auto expectedDetail = pipeline.render(b, PreviewTier::Standard, cancellation.token());
        ASSERT_TRUE(detail.hasValue() && expectedDetail.hasValue());
        expectConsistencyPixels(detail.value().image, expectedDetail.value().image);
    }
    QImage exported;
    for (const auto& input : {*actual, *reference})
    {
        const auto catalogPath = input.source.path + QStringLiteral(".db");
        ASSERT_TRUE(registerConsistencySource(input, catalogPath));
        ExportFileRequest output{input.source, input.source.path + QStringLiteral(".png"), catalogPath, {}, {}};
        output.options.format = export_::RasterExportFormat::Png;
        output.options.includeMetadata = false;
        output.recipeOverride = types::DevelopRecipe{input.params, input.localMasks};
        const auto report = exporter.execute(ExportRequest{output}, cancellation.token(), {});
        ASSERT_TRUE(report.hasValue());
        ASSERT_EQ(report.value().succeededCount, 1);
        if (exported.isNull())
            exported = QImage(output.outputPath);
        else
            expectConsistencyPixels(QImage(output.outputPath), exported);
    }
}

TEST_P(RasterConsistencyTest, NormalToolNativeAndLocalExportUseSourceOrientedPixels)
{
    (void)test::application();
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const int orientation = (GetParam() - 1) % 8 + 1;
    const bool cropped = GetParam() > 8;
    const auto path = directory.filePath(QStringLiteral("source.jpg"));
    const auto encoded = writeConsistencyJpeg(path, orientation);
    ASSERT_FALSE(encoded.isNull());
    const auto oriented = orientReference(encoded, orientation);
    const auto canonical = cropped ? orientReference(oriented, 6) : oriented;
    types::DevelopParams params;
    if (cropped)
    {
        params.rightAngleRotation = types::RightAngleRotation::Clockwise90;
        params.crop = {0.13, 0.21, 0.83, 0.91};
    }
    const auto plan = geometry::resolveGeometryPlan(canonical.width(), canonical.height(), params.crop, 0);
    ASSERT_TRUE(plan.hasValue());
    const auto region = plan.value().developRegion;
    const auto expected = canonical.copy(region.x, region.y, region.width, region.height);
    QFile file(path);
    ASSERT_TRUE(file.open(QIODevice::ReadOnly));
    const QFileInfo info(path);
    const types::SourceFingerprint fingerprint{info.size(),
                                               info.lastModified().toMSecsSinceEpoch(),
                                               QCryptographicHash::hash(file.readAll(), QCryptographicHash::Sha256)};
    const auto binding = preview::capturePreviewSourceBinding(path, fingerprint);
    ASSERT_TRUE(binding);
    PreviewRequest request{
        {{}, path, 1},
        {path, QStringLiteral("jpg"), QStringLiteral("source.jpg"), types::SupportedFileKind::RasterImage},
        {200, 200},
        params,
        1};
    request.sourceReadContext = PreviewSourceReadContext{1, QStringLiteral("consistency"), path, binding};
    ComputePermitPool permits(1);
    FilePreviewPipeline pipeline(directory.filePath(QStringLiteral("cache")), permits);
    FileExportPipeline exporter(flexraw::test::testPathIdentityService());
    const types::CancellationSource cancellation;
    const auto normal = pipeline.render(request, PreviewTier::Standard, cancellation.token());
    ASSERT_TRUE(normal.hasValue());
    ASSERT_TRUE(normal.value().samplingGeometry);
    EXPECT_EQ(normal.value().samplingGeometry->frameRegion, region);
    EXPECT_EQ(normal.value().samplingGeometry->sourceOrientation, orientation);
    expectConsistencyPixels(normal.value().image, expected);
    FilePreviewPipeline disk(directory.filePath(QStringLiteral("cache")), permits);
    const auto cached = disk.render(request, PreviewTier::Standard, cancellation.token());
    ASSERT_TRUE(cached.hasValue());
    EXPECT_TRUE(cached.value().stats.sourceCacheHit);
    EXPECT_EQ(cached.value().samplingGeometry, normal.value().samplingGeometry);
    expectConsistencyPixels(cached.value().image, expected);
    auto toolRequest = request;
    toolRequest.params.crop = {};
    toolRequest.role = client::PreviewFrameRole::EditableTool;
    const auto tool = pipeline.render(toolRequest, PreviewTier::Standard, cancellation.token());
    ASSERT_TRUE(tool.hasValue());
    expectConsistencyPixels(tool.value().image, canonical);
    auto beforeRequest = request;
    beforeRequest.params = {};
    beforeRequest.role = client::PreviewFrameRole::Before;
    const auto before = pipeline.render(beforeRequest, PreviewTier::Standard, cancellation.token());
    ASSERT_TRUE(before.hasValue());
    expectConsistencyPixels(before.value().image, oriented);
    for (const auto& parent : {request, toolRequest})
    {
        const bool toolRole = parent.role == client::PreviewFrameRole::EditableTool;
        const auto reference = toolRole ? canonical : expected;
        auto detailRequest = parent;
        detailRequest.role = client::PreviewFrameRole::Detail;
        detailRequest.detailRegion = PreviewDetailRegion{static_cast<std::uint32_t>(reference.width() - 7),
                                                         static_cast<std::uint32_t>(reference.height() - 9),
                                                         7,
                                                         9};
        const auto detail = pipeline.render(detailRequest, PreviewTier::Standard, cancellation.token());
        ASSERT_TRUE(detail.hasValue());
        expectConsistencyPixels(detail.value().image,
                                reference.copy(reference.width() - 7, reference.height() - 9, 7, 9));
    }
    ExportFileRequest output{request.source, directory.filePath(QStringLiteral("result.png")), {}, params, {}};
    output.options.format = export_::RasterExportFormat::Png;
    output.options.includeMetadata = false;
    const auto report = exporter.execute(ExportRequest{output}, cancellation.token(), {});
    ASSERT_TRUE(report.hasValue());
    ASSERT_EQ(report.value().succeededCount, 1);
    expectConsistencyPixels(QImage(output.outputPath), expected);
}

INSTANTIATE_TEST_SUITE_P(ExifAndUserRotation, RasterConsistencyTest, ::testing::Range(1, 17));

TEST(RasterConsistency, WorkingColorAndEmptyZeroDisabledUseOneGridAndLocalExport)
{
    (void)test::application();
    for (const auto profile : {QColorSpace{}, QColorSpace(QColorSpace::AdobeRgb), QColorSpace(QColorSpace::DisplayP3)})
    {
        QTemporaryDir directory;
        ASSERT_TRUE(directory.isValid());
        const auto path = directory.filePath(QStringLiteral("profiled.png"));
        QImage source(53, 37, QImage::Format_RGBA8888);
        source.setColorSpace(profile);
        for (int y = 0; y < source.height(); ++y)
            for (int x = 0; x < source.width(); ++x)
                source.setPixelColor(x, y, QColor(40 + x * 2, 30 + y * 3, 70 + (x + y) % 100));
        ASSERT_TRUE(source.save(path));
        auto working = source;
        if (profile.isValid())
            working = working.convertedToColorSpace(QColorSpace(QColorSpace::SRgb));
        else
            working.setColorSpace(QColorSpace(QColorSpace::SRgb));
        QFile file(path);
        ASSERT_TRUE(file.open(QIODevice::ReadOnly));
        const QFileInfo info(path);
        const types::SourceFingerprint fingerprint{
            info.size(),
            info.lastModified().toMSecsSinceEpoch(),
            QCryptographicHash::hash(file.readAll(), QCryptographicHash::Sha256)};
        const auto binding = preview::capturePreviewSourceBinding(path, fingerprint);
        ASSERT_TRUE(binding);
        const types::FileDescriptor descriptor{
            path, QStringLiteral("png"), QStringLiteral("profiled.png"), types::SupportedFileKind::RasterImage};
        const auto catalogPath = directory.filePath(QStringLiteral("catalog.db"));
        const auto opened = catalog::CatalogDatabase::open(catalogPath);
        ASSERT_TRUE(opened.hasValue());
        catalog::CatalogPhotoRepository photos(*opened.value());
        ASSERT_TRUE(photos.upsert({{descriptor, types::FileScanStatus::Ready}}).hasValue());
        const auto found = photos.findBySourcePath(path);
        ASSERT_TRUE(found.hasValue() && found.value());
        ASSERT_TRUE(photos.establishSourceFingerprint(found.value()->id, fingerprint).hasValue());
        types::LocalMaskSourceBasis basis{fingerprint.sizeBytes, fingerprint.modifiedAtMs, {}, 53, 37, 1};
        basis.sha256.emplace();
        std::copy_n(reinterpret_cast<const std::uint8_t*>(fingerprint.sha256.constData()), 32, basis.sha256->begin());
        types::LocalMaskId id;
        id.bytes.back() = 1;
        ComputePermitPool permits(1);
        FilePreviewPipeline pipeline(directory.filePath(QStringLiteral("cache")), permits);
        FileExportPipeline exporter(flexraw::test::testPathIdentityService());
        const types::CancellationSource cancellation;
        QImage smallFinal;
        QImage smallInteractive;
        for (int mode = 0; mode < 3; ++mode)
        {
            SCOPED_TRACE(mode);
            PreviewRequest request{{{}, path, 1}, descriptor, {200, 200}, {}, 1};
            request.sourceReadContext = PreviewSourceReadContext{1, QStringLiteral("profile"), path, binding};
            if (mode != 0)
                request.localMasks = {basis,
                                      {{id,
                                        mode == 1,
                                        types::LinearGradientMask{{0.1, 0.2}, {0.8, 0.9}, false},
                                        mode == 1 ? 0.0F : 1.0F}}};
            const auto result = pipeline.render(request, PreviewTier::Standard, cancellation.token());
            ASSERT_TRUE(result.hasValue());
            expectConsistencyPixels(result.value().image, working);
            FilePreviewPipeline disk(directory.filePath(QStringLiteral("cache")), permits);
            const auto cached = disk.render(request, PreviewTier::Standard, cancellation.token());
            ASSERT_TRUE(cached.hasValue());
            EXPECT_TRUE(cached.value().stats.sourceCacheHit);
            expectConsistencyPixels(cached.value().image, working);
            ExportFileRequest output{descriptor, directory.filePath(QStringLiteral("result.png")), catalogPath, {}, {}};
            output.options.format = export_::RasterExportFormat::Png;
            output.options.includeMetadata = false;
            output.recipeOverride = types::DevelopRecipe{request.params, request.localMasks};
            const auto report = exporter.execute(ExportRequest{output}, cancellation.token(), {});
            ASSERT_TRUE(report.hasValue());
            ASSERT_EQ(report.value().succeededCount, 1);
            expectConsistencyPixels(QImage(output.outputPath), working);
            request.params.crop = {0.13, 0.21, 0.83, 0.91};
            request.params.rightAngleRotation = types::RightAngleRotation::Clockwise90;
            request.targetSize = {31, 23};
            for (const auto modeValue : {PreviewRenderMode::Final, PreviewRenderMode::Interactive})
            {
                request.renderMode = modeValue;
                const auto small = pipeline.render(request, PreviewTier::Standard, cancellation.token());
                ASSERT_TRUE(small.hasValue());
                auto& reference = modeValue == PreviewRenderMode::Final ? smallFinal : smallInteractive;
                if (mode == 0)
                    reference = small.value().image;
                else
                    expectConsistencyPixels(small.value().image, reference);
            }
        }
    }
}

TEST(RasterConsistency, DecoderPreservesCancellationBeforeRead)
{
    const types::CancellationSource cancellation;
    cancellation.requestCancellation();
    const auto token = cancellation.token();
    const auto result = image::qt_adapter::decodeOrientedWorkingRaster(QStringLiteral("unread.png"), &token);
    ASSERT_TRUE(result.hasError());
    EXPECT_EQ(result.error().code, types::ErrorCode::Cancelled);
}

}  // namespace
}  // namespace flexraw::core::orchestration
