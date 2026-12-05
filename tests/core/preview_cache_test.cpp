#include "preview_cache.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QJsonDocument>
#include <QJsonObject>

#include <gtest/gtest.h>

namespace flexraw::core::preview {
namespace {

// 목적: preview cache test용 원본 파일 생성
// 입력: path: 생성할 원본 파일 경로
// 출력: 파일 생성 성공 여부
[[nodiscard]] bool createSourceFile(const QString& path)
{
    QFile sourceFile(path);

    if (!sourceFile.open(QIODevice::WriteOnly)) {
        return false;
    }

    return sourceFile.write("preview-cache-source") > 0;
}

TEST(PreviewCache, ReturnsMissForNewEntry)
{
    QTemporaryDir folder;
    ASSERT_TRUE(folder.isValid());

    const QString sourcePath = QDir(folder.path()).filePath(QStringLiteral("source.dng"));
    ASSERT_TRUE(createSourceFile(sourcePath));
    const PreviewCache cache(QDir(folder.path()).filePath(QStringLiteral("cache")));

    const PreviewCacheLookupResult result = cache.load(sourcePath, PreviewCacheTier::Thumbnail, QSize{128, 128});

    ASSERT_TRUE(result.hasValue());
    EXPECT_FALSE(result.value().hit);
    EXPECT_TRUE(result.value().image.isNull());
}

TEST(PreviewCache, StoresAndLoadsCurrentPreview)
{
    QTemporaryDir folder;
    ASSERT_TRUE(folder.isValid());

    const QString sourcePath = QDir(folder.path()).filePath(QStringLiteral("source.dng"));
    ASSERT_TRUE(createSourceFile(sourcePath));
    const PreviewCache cache(QDir(folder.path()).filePath(QStringLiteral("cache")));
    QImage image(2, 1, QImage::Format_RGBA8888);
    image.fill(Qt::red);

    const PreviewCacheStoreResult storeResult =
        cache.store(sourcePath, PreviewCacheTier::Standard, QSize{2, 1}, image, QSize{6000, 4000},
            PreviewSourceGrid{{6000, 4000}, {2, 1}, 6, true});
    ASSERT_TRUE(storeResult.hasValue()) << storeResult.error().message.toStdString();

    const PreviewCacheLookupResult loadResult = cache.load(sourcePath, PreviewCacheTier::Standard, QSize{2, 1});

    ASSERT_TRUE(loadResult.hasValue());
    ASSERT_TRUE(loadResult.value().hit);
    EXPECT_EQ(QColor(Qt::red), loadResult.value().image.pixelColor(0, 0));
    EXPECT_EQ(QSize(6000, 4000), loadResult.value().sourceSize);
    EXPECT_EQ(loadResult.value().sourceGrid, (PreviewSourceGrid{{6000, 4000}, {2, 1}, 6, true}));
}

TEST(PreviewCache, InvalidatesEntryWhenSourceMtimeChanges)
{
    QTemporaryDir folder;
    ASSERT_TRUE(folder.isValid());

    const QString sourcePath = QDir(folder.path()).filePath(QStringLiteral("source.dng"));
    ASSERT_TRUE(createSourceFile(sourcePath));
    const PreviewCache cache(QDir(folder.path()).filePath(QStringLiteral("cache")));
    QImage image(2, 1, QImage::Format_RGBA8888);
    image.fill(Qt::blue);

    const PreviewCacheStoreResult storeResult =
        cache.store(sourcePath, PreviewCacheTier::Thumbnail, QSize{2, 1}, image);
    ASSERT_TRUE(storeResult.hasValue()) << storeResult.error().message.toStdString();

    const QFileInfo sourceInfo(sourcePath);
    QFile sourceFile(sourcePath);
    ASSERT_TRUE(sourceFile.open(QIODevice::ReadWrite));
    ASSERT_TRUE(sourceFile.setFileTime(sourceInfo.lastModified().addSecs(2), QFileDevice::FileModificationTime));
    sourceFile.close();

    const PreviewCacheLookupResult loadResult =
        cache.load(sourcePath, PreviewCacheTier::Thumbnail, QSize{2, 1});

    ASSERT_TRUE(loadResult.hasValue());
    EXPECT_FALSE(loadResult.value().hit);
}

TEST(PreviewCache, DoesNotPersistStandardSourceWithoutGridProof)
{
    QTemporaryDir folder;
    const QString source = QDir(folder.path()).filePath(QStringLiteral("source.dng"));
    ASSERT_TRUE(createSourceFile(source));
    PreviewCache cache(QDir(folder.path()).filePath(QStringLiteral("cache")));
    QImage image(2, 1, QImage::Format_RGBA8888);
    image.fill(Qt::red);
    ASSERT_TRUE(cache.store(source, PreviewCacheTier::Standard, {2, 1}, image, QSize{6000, 4000}).hasValue());
    const auto loaded = cache.load(source, PreviewCacheTier::Standard, {2, 1});
    ASSERT_TRUE(loaded.hasValue());
    EXPECT_FALSE(loaded.value().hit);
    EXPECT_TRUE(cache.store(QDir(folder.path()).filePath(QStringLiteral("missing.dng")),
        PreviewCacheTier::Standard, {2, 1}, image, QSize{6000, 4000}).hasError());
    EXPECT_TRUE(cache
                    .store(source,
                           PreviewCacheTier::Standard,
                           {2, 1},
                           image,
                           QSize{6000, 4000},
                           PreviewSourceGrid{{6000, 4000}, {3, 1}, 6, true})
                    .hasError());
}

TEST(PreviewCache, ThumbnailWithoutSourceGeometryKeepsItAbsent)
{
    QTemporaryDir folder;
    const QString source = QDir(folder.path()).filePath(QStringLiteral("source.dng"));
    ASSERT_TRUE(createSourceFile(source));
    PreviewCache cache(QDir(folder.path()).filePath(QStringLiteral("cache")));
    QImage image(2, 1, QImage::Format_RGBA8888);
    image.fill(Qt::red);
    ASSERT_TRUE(cache.store(source, PreviewCacheTier::Thumbnail, {2, 1}, image).hasValue());
    const auto loaded = cache.load(source, PreviewCacheTier::Thumbnail, {2, 1});
    ASSERT_TRUE(loaded.hasValue());
    ASSERT_TRUE(loaded.value().hit);
    EXPECT_FALSE(loaded.value().sourceSize);
    EXPECT_FALSE(loaded.value().sourceGrid);
}

TEST(PreviewCache, RejectsLegacyMissingFractionalOrContradictoryPersistedGrid)
{
    for (int corruption = 0; corruption < 9; ++corruption)
    {
        SCOPED_TRACE(corruption);
        QTemporaryDir folder;
        const QString source = QDir(folder.path()).filePath(QStringLiteral("source.dng"));
        ASSERT_TRUE(createSourceFile(source));
        const QString root = QDir(folder.path()).filePath(QStringLiteral("cache"));
        PreviewCache cache(root);
        QImage image(2, 1, QImage::Format_RGBA8888);
        image.fill(Qt::red);
        ASSERT_TRUE(cache
                        .store(source,
                               PreviewCacheTier::Standard,
                               {2, 1},
                               image,
                               QSize{6000, 4000},
                               PreviewSourceGrid{{6000, 4000}, {2, 1}, 6, true})
                        .hasValue());
        QDir entries(QDir(root).filePath(QStringLiteral("standard")));
        const auto files = entries.entryList({QStringLiteral("*.json")}, QDir::Files);
        ASSERT_EQ(files.size(), 1);
        QFile metadata(entries.filePath(files.front()));
        ASSERT_TRUE(metadata.open(QIODevice::ReadOnly));
        auto object = QJsonDocument::fromJson(metadata.readAll()).object();
        metadata.close();
        auto grid = object.value(QStringLiteral("sourceGrid")).toObject();
        switch (corruption)
        {
        case 0:
            object.insert(QStringLiteral("formatVersion"), 7);
            break;
        case 1:
            object.remove(QStringLiteral("sourceGrid"));
            break;
        case 2:
            grid.insert(QStringLiteral("orientationApplied"), false);
            break;
        case 3:
            grid.insert(QStringLiteral("proxyWidth"), 2.5);
            break;
        case 4:
            grid.insert(QStringLiteral("fullWidth"), QStringLiteral("6000"));
            break;
        case 5:
            grid.insert(QStringLiteral("proxyWidth"), 3);
            break;
        case 6:
            object.insert(QStringLiteral("sourceWidth"), 0);
            break;
        case 7:
            grid.insert(QStringLiteral("orientation"), 9);
            break;
        case 8:
            object.insert(QStringLiteral("sourceWidth"), 6000.5);
            break;
        }
        if (corruption != 1)
        {
            object.insert(QStringLiteral("sourceGrid"), grid);
        }
        ASSERT_TRUE(metadata.open(QIODevice::WriteOnly | QIODevice::Truncate));
        ASSERT_GT(metadata.write(QJsonDocument(object).toJson()), 0);
        metadata.close();
        const auto loaded = cache.load(source, PreviewCacheTier::Standard, {2, 1});
        ASSERT_TRUE(loaded.hasValue());
        EXPECT_FALSE(loaded.value().hit);
    }
}

} // namespace
} // namespace flexraw::core::preview
