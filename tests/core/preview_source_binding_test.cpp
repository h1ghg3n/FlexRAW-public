#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>

#include <gtest/gtest.h>

#include "preview_cache.h"

namespace flexraw::core::preview
{
namespace
{

class PreviewSourceBindingTest : public testing::Test
{
protected:
    // 목적: 작은 source와 실제 fingerprint를 가진 cache fixture 준비
    // 입력: 없음
    // 출력: 실제 source와 검증 baseline
    void SetUp() override
    {
        ASSERT_TRUE(directory.isValid());
        path = QDir(directory.path()).filePath(QStringLiteral("source.dng"));
        QFile file(path);
        ASSERT_TRUE(file.open(QIODevice::WriteOnly));
        ASSERT_EQ(file.write("original"), 8);
        file.close();
        const QFileInfo info(path);
        binding =
            capturePreviewSourceBinding(path,
                                        {info.size(),
                                         info.lastModified().toMSecsSinceEpoch(),
                                         QCryptographicHash::hash(QByteArray("original"), QCryptographicHash::Sha256)});
        ASSERT_TRUE(binding);
        image = QImage(2, 1, QImage::Format_RGBA8888);
        image.fill(Qt::red);
    }

    QTemporaryDir directory;
    QString path;
    QImage image;
    std::optional<PreviewSourceBinding> binding;
};

TEST_F(PreviewSourceBindingTest, PreservesEntryBindingAndNeverRelabelsDifferentHash)
{
    PreviewCache cache(directory.path());
    ASSERT_TRUE(cache.store(path, PreviewCacheTier::Thumbnail, {2, 1}, image, {}, {}, binding).hasValue());
    const auto hit = cache.load(path, PreviewCacheTier::Thumbnail, {2, 1}, binding);
    ASSERT_TRUE(hit.hasValue());
    ASSERT_TRUE(hit.value().hit);
    EXPECT_EQ(hit.value().sourceBinding, binding);
    auto changed = *binding;
    changed.fingerprint.sha256[0] ^= 1;
    const auto miss = cache.load(path, PreviewCacheTier::Thumbnail, {2, 1}, changed);
    ASSERT_TRUE(miss.hasValue());
    EXPECT_FALSE(miss.value().hit);
    const auto retained = cache.load(path, PreviewCacheTier::Thumbnail, {2, 1}, binding);
    ASSERT_TRUE(retained.hasValue());
    EXPECT_TRUE(retained.value().hit);
    EXPECT_EQ(retained.value().sourceBinding, binding);
}

TEST_F(PreviewSourceBindingTest, KeepsUnboundEntryUnboundAfterVerification)
{
    PreviewCache cache(directory.path());
    ASSERT_TRUE(cache.store(path, PreviewCacheTier::Thumbnail, {2, 1}, image).hasValue());
    const auto bound = cache.load(path, PreviewCacheTier::Thumbnail, {2, 1}, binding);
    ASSERT_TRUE(bound.hasValue());
    EXPECT_FALSE(bound.value().hit);
    const auto legacy = cache.load(path, PreviewCacheTier::Thumbnail, {2, 1});
    ASSERT_TRUE(legacy.hasValue());
    EXPECT_TRUE(legacy.value().hit);
    EXPECT_FALSE(legacy.value().sourceBinding);
}

TEST_F(PreviewSourceBindingTest, RejectsChangedSizeWithRestoredMtimeAndMalformedBinding)
{
    PreviewCache cache(directory.path());
    auto invalid = *binding;
    invalid.fingerprint.sha256.clear();
    const auto malformed = cache.load(path, PreviewCacheTier::Thumbnail, {2, 1}, invalid);
    ASSERT_TRUE(malformed.hasError());
    EXPECT_EQ(malformed.error().code, types::ErrorCode::InvalidArgument);
    ASSERT_TRUE(cache.store(path, PreviewCacheTier::Thumbnail, {2, 1}, image, {}, {}, binding).hasValue());
    QFile file(path);
    ASSERT_TRUE(file.open(QIODevice::Append));
    ASSERT_EQ(file.write("changed"), 7);
    ASSERT_TRUE(file.flush());
    ASSERT_TRUE(file.setFileTime(QDateTime::fromMSecsSinceEpoch(binding->fingerprint.modifiedAtMs),
                                 QFileDevice::FileModificationTime));
    file.close();
    const auto loaded = cache.load(path, PreviewCacheTier::Thumbnail, {2, 1}, binding);
    ASSERT_TRUE(loaded.hasError());
    EXPECT_EQ(loaded.error().code, types::ErrorCode::Conflict);
    EXPECT_TRUE(cache.store(path, PreviewCacheTier::Thumbnail, {2, 1}, image, {}, {}, binding).hasError());
}

TEST_F(PreviewSourceBindingTest, RejectsV5AndMalformedStoredBindingWithoutFallback)
{
    PreviewCache cache(directory.path());
    for (int corruption = 0; corruption != 3; ++corruption)
    {
        SCOPED_TRACE(corruption);
        ASSERT_TRUE(cache.store(path, PreviewCacheTier::Thumbnail, {2, 1}, image, {}, {}, binding).hasValue());
        QDir entries(QDir(directory.path()).filePath(QStringLiteral("thumbnail")));
        const auto files = entries.entryList({QStringLiteral("*.json")}, QDir::Files);
        ASSERT_EQ(files.size(), 1);
        QFile metadata(entries.filePath(files.front()));
        ASSERT_TRUE(metadata.open(QIODevice::ReadOnly));
        auto object = QJsonDocument::fromJson(metadata.readAll()).object();
        metadata.close();
        auto stored = object.value(QStringLiteral("sourceBinding")).toObject();
        if (corruption == 0)
        {
            object.insert(QStringLiteral("formatVersion"), 5);
        }
        else if (corruption == 1)
        {
            stored.insert(QStringLiteral("sha256"), QStringLiteral("invalid"));
        }
        else
        {
            stored.insert(QStringLiteral("sizeBytes"), static_cast<double>(binding->fingerprint.sizeBytes));
        }
        object.insert(QStringLiteral("sourceBinding"), stored);
        ASSERT_TRUE(metadata.open(QIODevice::WriteOnly | QIODevice::Truncate));
        ASSERT_GT(metadata.write(QJsonDocument(object).toJson()), 0);
        metadata.close();
        const auto loaded = cache.load(path, PreviewCacheTier::Thumbnail, {2, 1}, binding);
        ASSERT_TRUE(loaded.hasValue());
        EXPECT_FALSE(loaded.value().hit);
    }
}

}  // namespace
}  // namespace flexraw::core::preview
