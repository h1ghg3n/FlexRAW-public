#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

#include <QBuffer>
#include <QColorSpace>
#include <QDir>
#include <QFile>
#include <QImageIOHandler>
#include <QImageReader>
#include <QTemporaryDir>
#include <QTransform>

#include <gtest/gtest.h>

#include "thumbnail_preview.h"

namespace flexraw::core::preview {
namespace {

// 목적: image plugin 없이 raster preview test용 BMP 파일 생성
// 입력: path: 생성할 BMP 파일 경로
// 출력: 파일 생성 성공 여부
[[nodiscard]] bool createBitmapFile(const QString& path)
{
    const QByteArray bitmap = QByteArray::fromHex(
        "424d3e0000000000000036000000"
        "28000000020000000100000001001800000000000800000000000000000000000000000000000000"
        "ff0000ff00000000");
    QFile file(path);

    if (!file.open(QIODevice::WriteOnly)) {
        return false;
    }

    return file.write(bitmap) == bitmap.size();
}

// 목적: standard RAW preview test용 move-only RGB raster 생성
// 입력: orientation: pixel storage에 아직 적용되지 않은 회전
// 출력: red/green 2x1 RGB preview 값
[[nodiscard]] raw::RawPreviewImage makeRawPreviewImage(
    const raw::RawPreviewOrientation orientation = raw::RawPreviewOrientation::AsDecoded,
    const int sourceFlip = 0)
{
    std::optional<raw::RawDecodedRaster8> raster =
        raw::RawDecodedRaster8::create(std::vector<std::uint8_t>{255, 0, 0, 0, 255, 0},
                                       2,
                                       1,
                                       6,
                                       raw::RawRasterLayout::Rgb8,
                                       orientation,
                                       raw::RawDecodeObservation{2, 1, 2, 1, sourceFlip});
    return raw::RawPreviewImage{std::move(raster.value()), raw::RawDecodeDiagnostics{}};
}

TEST(ThumbnailPreview, RejectsInvalidTargetSize)
{
    const raw::RawThumbnail thumbnail{
        QByteArray::fromHex("ff000000ff00"),
        raw::ThumbnailFormat::Bitmap,
        2,
        1,
        3,
        8,
    };

    const ThumbnailPreviewResult result = createThumbnailPreview(thumbnail, QSize{});

    ASSERT_TRUE(result.hasError());
    EXPECT_EQ(types::ErrorCode::InvalidArgument, result.error().code);
}

TEST(ThumbnailPreview, CopiesBitmapThumbnailIntoOwnedImage)
{
    const raw::RawThumbnail thumbnail{
        QByteArray::fromHex("ff000000ff00"),
        raw::ThumbnailFormat::Bitmap,
        2,
        1,
        3,
        8,
    };

    const ThumbnailPreviewResult result = createThumbnailPreview(thumbnail, QSize{2, 1});

    ASSERT_TRUE(result.hasValue());
    EXPECT_EQ(2, result.value().width());
    EXPECT_EQ(1, result.value().height());
    EXPECT_EQ(QColor(Qt::red), result.value().pixelColor(0, 0));
    EXPECT_EQ(QColor(Qt::green), result.value().pixelColor(1, 0));
}

TEST(ThumbnailPreview, AppliesEmbeddedOrientationBeforeDownscale)
{
    const raw::RawThumbnail thumbnail{
        QByteArray::fromHex("ff000000ff00"),
        raw::ThumbnailFormat::Bitmap,
        2,
        1,
        3,
        8,
        raw::RawPreviewOrientation::Rotate90Clockwise,
    };

    const ThumbnailPreviewResult result = createThumbnailPreview(thumbnail, QSize{1, 2});

    ASSERT_TRUE(result.hasValue());
    EXPECT_EQ(1, result.value().width());
    EXPECT_EQ(2, result.value().height());
    EXPECT_EQ(QColor(Qt::red), result.value().pixelColor(0, 0));
    EXPECT_EQ(QColor(Qt::green), result.value().pixelColor(0, 1));
}

TEST(ThumbnailPreview, ConvertsStandardRawPreviewIntoOwnedImage)
{
    const raw::RawPreviewImage image = makeRawPreviewImage();

    const ThumbnailPreviewResult result = createStandardRawPreview(image, QSize{2, 1});

    ASSERT_TRUE(result.hasValue());
    EXPECT_EQ(2, result.value().width());
    EXPECT_EQ(1, result.value().height());
    EXPECT_EQ(QColor(Qt::red), result.value().pixelColor(0, 0));
    EXPECT_EQ(QColor(Qt::green), result.value().pixelColor(1, 0));
}

TEST(ThumbnailPreview, AppliesStandardRawPreviewOrientation)
{
    const raw::RawPreviewImage image = makeRawPreviewImage(raw::RawPreviewOrientation::Rotate90Clockwise);

    const ThumbnailPreviewResult result = createStandardRawPreview(image, QSize{2, 2});

    ASSERT_TRUE(result.hasValue());
    EXPECT_EQ(1, result.value().width());
    EXPECT_EQ(2, result.value().height());
    EXPECT_EQ(QColor(Qt::red), result.value().pixelColor(0, 0));
    EXPECT_EQ(QColor(Qt::green), result.value().pixelColor(0, 1));
}

TEST(ThumbnailPreview, AppliesStandardRawPreviewRotation180)
{
    const raw::RawPreviewImage image = makeRawPreviewImage(raw::RawPreviewOrientation::Rotate180);

    const ThumbnailPreviewResult result = createStandardRawPreview(image, QSize{2, 1});

    ASSERT_TRUE(result.hasValue());
    EXPECT_EQ(QColor(Qt::green), result.value().pixelColor(0, 0));
    EXPECT_EQ(QColor(Qt::red), result.value().pixelColor(1, 0));
}

TEST(ThumbnailPreview, RejectsIncompleteBitmapData)
{
    const raw::RawThumbnail thumbnail{
        QByteArray::fromHex("ff0000"),
        raw::ThumbnailFormat::Bitmap,
        2,
        1,
        3,
        8,
    };

    const ThumbnailPreviewResult result = createThumbnailPreview(thumbnail, QSize{2, 1});

    ASSERT_TRUE(result.hasError());
    EXPECT_EQ(types::ErrorCode::DecodeFailed, result.error().code);
}

TEST(ThumbnailPreview, PropagatesRawReaderFailure)
{
    QTemporaryDir folder;
    ASSERT_TRUE(folder.isValid());

    const ThumbnailPreviewResult result =
        loadRawThumbnailPreview(QDir(folder.path()).filePath(QStringLiteral("missing.dng")), QSize{128, 128});

    ASSERT_TRUE(result.hasError());
    EXPECT_EQ(types::ErrorCode::NotFound, result.error().code);
}

TEST(ThumbnailPreview, LoadsRasterImagePreview)
{
    QTemporaryDir folder;
    ASSERT_TRUE(folder.isValid());

    const QString imagePath = QDir(folder.path()).filePath(QStringLiteral("sample.bmp"));
    ASSERT_TRUE(createBitmapFile(imagePath));

    const types::FileDescriptor file{
        imagePath,
        QStringLiteral("bmp"),
        QStringLiteral("sample.bmp"),
        types::SupportedFileKind::RasterImage,
    };
    const ThumbnailPreviewResult result = loadFilePreview(file, QSize{2, 2});

    ASSERT_TRUE(result.hasValue());
    EXPECT_EQ(2, result.value().width());
    EXPECT_EQ(1, result.value().height());
    EXPECT_EQ(QColor(Qt::blue), result.value().pixelColor(0, 0));
}

TEST(ThumbnailPreview, RetainsOriginalFlipWhenDecoderAlreadyAppliedOrientation)
{
    const auto decoded = makeRawPreviewImage(raw::RawPreviewOrientation::AsDecoded, 6);
    const auto result = createStandardRawPreviewSource(decoded, QSize{20, 20});
    ASSERT_TRUE(result.hasValue());
    ASSERT_TRUE(result.value().sourceGrid);
    EXPECT_EQ(result.value().sourceGrid->sourceOrientation, 6);
    EXPECT_EQ(result.value().sourceGrid->orientedFullGeometry, (types::PixelSize{2, 1}));
    EXPECT_EQ(result.value().image.size(), QSize(2, 1));
    EXPECT_EQ(result.value().image.pixelColor(0, 0), QColor(Qt::red));
    EXPECT_EQ(result.value().image.pixelColor(1, 0), QColor(Qt::green));
}

TEST(ThumbnailPreview, CarriesGridAfterApplyingPendingOrientationExactlyOnce)
{
    const auto decoded = makeRawPreviewImage(raw::RawPreviewOrientation::Rotate90Clockwise, 6);
    const auto result = createStandardRawPreviewSource(decoded, QSize{20, 20});
    ASSERT_TRUE(result.hasValue());
    ASSERT_TRUE(result.value().sourceGrid);
    EXPECT_EQ(result.value().sourceGrid->sourceOrientation, 6);
    EXPECT_EQ(result.value().sourceGrid->orientedFullGeometry, (types::PixelSize{1, 2}));
    EXPECT_TRUE(isValidPreviewSourceGrid(*result.value().sourceGrid, {1, 2}));
    const auto legacy = createStandardRawPreview(decoded, QSize{20, 20});
    ASSERT_TRUE(legacy.hasValue());
    EXPECT_EQ(result.value().image, legacy.value());
}

TEST(ThumbnailPreview, KeepsLegacyImageWithoutGuessingUnknownOrContradictoryGrid)
{
    for (const auto flip : {7, -1, 0})
    {
        const auto decoded = makeRawPreviewImage(raw::RawPreviewOrientation::Rotate90Clockwise, flip);
        const auto result = createStandardRawPreviewSource(decoded, QSize{20, 20});
        ASSERT_TRUE(result.hasValue());
        EXPECT_FALSE(result.value().image.isNull());
        EXPECT_FALSE(result.value().sourceGrid);
    }
}

// 목적: 실제 JPEG decoder가 읽을 수 있는 최소 EXIF orientation fixture 생성
// 입력: 저장 경로와 EXIF orientation
// 출력: 파일 저장 성공 여부; decode/pixel transform은 production API가 수행
bool writeOrientedRasterFixture(const QString& path, std::uint8_t orientation)
{
    QImage image(9, 5, QImage::Format_RGB888);
    image.fill(Qt::red);
    image.setPixelColor(0, 0, Qt::blue);
    QByteArray jpeg;
    QBuffer buffer(&jpeg);
    if (!buffer.open(QIODevice::WriteOnly) || !image.save(&buffer, "JPEG"))
        return false;
    QByteArray payload = QByteArray::fromHex("45786966000049492a0008000000010012010300010000000000000000000000");
    payload[24] = static_cast<char>(orientation);
    jpeg.insert(2, QByteArray::fromHex("ffe10022") + payload);
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(jpeg) == jpeg.size();
}

TEST(ThumbnailPreview, RasterEntriesShareDecoderOrientationAndGrid)
{
    QTemporaryDir directory;
    for (const std::uint8_t orientation : {3, 6, 8})
    {
        const QString path = QDir(directory.path()).filePath(QStringLiteral("rotated.jpg"));
        ASSERT_TRUE(writeOrientedRasterFixture(path, orientation));
        const types::FileDescriptor descriptor{
            path, QStringLiteral("jpg"), QStringLiteral("rotated.jpg"), types::SupportedFileKind::RasterImage};
        const QImage untransformed = QImageReader(path).read();
        ASSERT_EQ(untransformed.size(), QSize(9, 5));
        const auto legacy = loadFullFilePreviewSource(descriptor);
        ASSERT_TRUE(legacy.hasValue());
        EXPECT_TRUE(legacy.value().sourceGrid);
        const auto full = loadFullRasterPreviewSource(descriptor);
        const auto proxy = loadStandardRasterPreviewSource(descriptor, {4, 4});
        ASSERT_TRUE(full.hasValue());
        ASSERT_TRUE(proxy.hasValue());
        ASSERT_TRUE(full.value().sourceGrid);
        ASSERT_TRUE(proxy.value().sourceGrid);
        const int angle = orientation == 3 ? 180 : orientation == 6 ? 90 : 270;
        auto expected = untransformed.transformed(QTransform{}.rotate(angle));
        expected.setColorSpace(QColorSpace(QColorSpace::SRgb));
        EXPECT_EQ(full.value().image, expected);
        EXPECT_EQ(legacy.value().image, expected);
        EXPECT_EQ(full.value().sourceGrid->sourceOrientation, orientation);
        EXPECT_EQ(full.value().sourceGrid->orientedFullGeometry,
                  (types::PixelSize{static_cast<std::uint32_t>(expected.width()),
                                    static_cast<std::uint32_t>(expected.height())}));
        EXPECT_EQ(proxy.value().image, expected.scaled({4, 4}, Qt::KeepAspectRatio, Qt::SmoothTransformation));
        EXPECT_EQ(proxy.value().sourceGrid->orientedFullGeometry, full.value().sourceGrid->orientedFullGeometry);
    }
}

TEST(ThumbnailPreview, RasterSupportsMirrorAndRejectsInvalidTarget)
{
    QTemporaryDir directory;
    const QString path = QDir(directory.path()).filePath(QStringLiteral("mirror.jpg"));
    ASSERT_TRUE(writeOrientedRasterFixture(path, 2));
    EXPECT_EQ(QImageReader(path).transformation(), QImageIOHandler::TransformationMirror);
    const types::FileDescriptor descriptor{
        path, QStringLiteral("jpg"), QStringLiteral("mirror.jpg"), types::SupportedFileKind::RasterImage};
    const auto full = loadFullRasterPreviewSource(descriptor);
    ASSERT_TRUE(full.hasValue());
    ASSERT_TRUE(full.value().sourceGrid);
    EXPECT_EQ(full.value().sourceGrid->sourceOrientation, 2);
    EXPECT_TRUE(loadStandardRasterPreviewSource(descriptor, {}).hasError());
    EXPECT_TRUE(loadFullFilePreviewSource(descriptor).hasValue());
}

TEST(ThumbnailPreview, AllRasterEntriesNormalizeWorkingColor)
{
    QTemporaryDir directory;
    const auto path = directory.filePath(QStringLiteral("profile.png"));
    QImage source(11, 7, QImage::Format_RGBA8888);
    source.fill(QColor(140, 70, 35));
    source.setColorSpace(QColorSpace(QColorSpace::DisplayP3));
    ASSERT_TRUE(source.save(path, "PNG"));
    const types::FileDescriptor descriptor{
        path, QStringLiteral("png"), QStringLiteral("profile.png"), types::SupportedFileKind::RasterImage};
    const auto masked = loadFullRasterPreviewSource(descriptor);
    ASSERT_TRUE(masked.hasValue());
    ASSERT_TRUE(masked.value().sourceGrid);
    const auto expected = source.convertedToColorSpace(QColorSpace(QColorSpace::SRgb));
    EXPECT_EQ(masked.value().image.pixelColor(3, 2), expected.pixelColor(3, 2));
    EXPECT_EQ(masked.value().image.colorSpace(), QColorSpace(QColorSpace::SRgb));
    const auto legacy = loadFullFilePreviewSource(descriptor);
    ASSERT_TRUE(legacy.hasValue());
    EXPECT_EQ(legacy.value().image.pixelColor(3, 2), expected.pixelColor(3, 2));
    EXPECT_EQ(legacy.value().image.colorSpace(), QColorSpace(QColorSpace::SRgb));
}

} // namespace
} // namespace flexraw::core::preview
