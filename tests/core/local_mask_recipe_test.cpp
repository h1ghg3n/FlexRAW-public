#include <array>
#include <atomic>
#include <barrier>
#include <limits>
#include <mutex>
#include <thread>

#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QTemporaryDir>
#include <QUuid>

#include <gtest/gtest.h>

#include "catalog_database.h"
#include "catalog_develop_repository.h"
#include "catalog_local_mask_codec.h"
#include "catalog_photo_repository.h"
#include "develop_history.h"

namespace flexraw::core
{
namespace
{

// 목적: source identity/geometry와 두 종류 mask가 포함된 저장 recipe 생성
// 입력: 없음
// 출력: disabled/0 EV 항목도 포함하는 validated recipe
[[nodiscard]] types::DevelopRecipe makeRecipe()
{
    types::DevelopRecipe recipe;
    recipe.params.exposureEv = 0.5F;
    types::LocalMaskSourceBasis basis;
    basis.sizeBytes = 9007199254740993LL;
    basis.modifiedAtMs = 123456789;
    basis.width = 6000;
    basis.height = 4000;
    basis.orientation = 6;
    basis.sha256 = std::array<std::uint8_t, 32>{};
    basis.sha256->fill(0xF1);
    recipe.localMasks.sourceBasis = basis;
    types::LocalExposureMask linear;
    linear.id.bytes[0] = 1;
    linear.geometry = types::LinearGradientMask{{-0.25, 0.1}, {1.25, 0.8}, true};
    linear.exposureEv = 1.25F;
    types::LocalExposureMask radial;
    radial.id.bytes[0] = 2;
    radial.enabled = false;
    radial.geometry = types::RadialGradientMask{{0.4, 0.6}, 0.2, 0.3, 0.7, 0.25, false};
    recipe.localMasks.masks = {linear, radial};
    return recipe;
}

// 목적: 테스트 Catalog에 안정적인 PhotoId를 등록
// 입력: database: 열린 임시 Catalog
// 출력: 새 사진 identity 또는 실패 시 0
[[nodiscard]] types::PhotoId storeRecipePhoto(catalog::CatalogDatabase& database)
{
    catalog::CatalogPhotoRepository photos(database);
    const QString path = QDir::temp().filePath(QStringLiteral("synthetic-local-mask.raw"));
    const catalog::CatalogEntry entry{
        {path, QStringLiteral("raw"), QStringLiteral("local-mask.raw"), types::SupportedFileKind::Raw},
        types::FileScanStatus::Ready};
    if (photos.upsert({entry}).hasError())
    {
        return {};
    }
    const auto photo = photos.findBySourcePath(path);
    return photo.hasValue() && photo.value().has_value() ? photo.value()->id : types::PhotoId{};
}

// 목적: fault injection용 별도 SQLite connection을 같은 thread에서 안전하게 소유
// 입력: path: 임시 Catalog 경로
// 출력: test 동안만 존재하는 connection
class RecipeSqlConnection
{
public:
    // 목적: 고유 이름의 fault-injection connection 생성
    // 입력: path: 임시 SQLite file
    // 출력: 열린 connection 또는 isOpen=false
    explicit RecipeSqlConnection(const QString& path, bool readOnly = false)
        : m_name(QUuid::createUuid().toString()),
          m_database(QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), m_name))
    {
        if (readOnly)
        {
            m_database.setConnectOptions(QStringLiteral("QSQLITE_OPEN_READONLY"));
        }
        m_database.setDatabaseName(path);
        (void)m_database.open();
    }

    // 목적: handle을 해제한 뒤 Qt connection registry 정리
    // 입력: 없음
    // 출력: connection과 file handle이 남지 않음
    ~RecipeSqlConnection()
    {
        m_database.close();
        m_database = {};
        QSqlDatabase::removeDatabase(m_name);
    }

    // 목적: 테스트가 실행할 SQLite handle 반환
    // 입력: 없음
    // 출력: fixture lifetime에 한정된 connection 참조
    [[nodiscard]] QSqlDatabase& database()
    {
        return m_database;
    }

private:
    QString m_name;
    QSqlDatabase m_database;
};

TEST(LocalMaskCatalogTest, RoundTripsBothShapesAndPreservesLargeFingerprintMetadata)
{
    QTemporaryDir directory;
    ASSERT_TRUE(directory.isValid());
    const auto path = QDir(directory.path()).filePath(QStringLiteral("recipe.flexraw-catalog"));
    const auto recipe = makeRecipe();
    types::PhotoId photoId;
    {
        auto database = catalog::CatalogDatabase::open(path);
        ASSERT_TRUE(database.hasValue());
        photoId = storeRecipePhoto(*database.value());
        ASSERT_GT(photoId.value, 0);
        catalog::CatalogDevelopRepository repository(*database.value());
        const auto saved = repository.saveRecipeState(photoId, recipe, 0);
        ASSERT_TRUE(saved.hasValue());
        EXPECT_EQ(saved.value().revision, 1U);
    }
    auto reopened = catalog::CatalogDatabase::open(path);
    ASSERT_TRUE(reopened.hasValue());
    catalog::CatalogDevelopRepository repository(*reopened.value());
    const auto loaded = repository.loadRecipeState(photoId);
    ASSERT_TRUE(loaded.hasValue());
    ASSERT_TRUE(loaded.value().has_value());
    EXPECT_EQ(loaded.value()->recipe, recipe);
    EXPECT_EQ(loaded.value()->revision, 1U);
}

TEST(LocalMaskCatalogTest, GuardsLegacyEntriesAndGlobalPatchPreservesLocalDocument)
{
    QTemporaryDir directory;
    auto database = catalog::CatalogDatabase::open(QDir(directory.path()).filePath(QStringLiteral("guard.db")));
    ASSERT_TRUE(database.hasValue());
    const auto id = storeRecipePhoto(*database.value());
    catalog::CatalogDevelopRepository repository(*database.value());
    auto recipe = makeRecipe();
    ASSERT_TRUE(repository.saveRecipeState(id, recipe, 0).hasValue());
    const auto readParams = repository.loadParams(id);
    const auto readState = repository.loadState(id);
    const auto writeParams = repository.saveParams(id, {});
    const auto writeState = repository.saveState(id, {}, 1);
    ASSERT_TRUE(readParams.hasError());
    ASSERT_TRUE(readState.hasError());
    ASSERT_TRUE(writeParams.hasError());
    ASSERT_TRUE(writeState.hasError());
    EXPECT_EQ(readParams.error().code, types::ErrorCode::UnsupportedFormat);
    EXPECT_EQ(readState.error().code, types::ErrorCode::UnsupportedFormat);
    EXPECT_EQ(writeParams.error().code, types::ErrorCode::UnsupportedFormat);
    EXPECT_EQ(writeState.error().code, types::ErrorCode::UnsupportedFormat);
    auto global = recipe.params;
    global.exposureEv = -0.75F;
    const auto patched = repository.patchGlobalParams(id, global, 1);
    ASSERT_TRUE(patched.hasValue());
    EXPECT_EQ(patched.value().recipe.localMasks, recipe.localMasks);
    EXPECT_EQ(patched.value().recipe.params, global);
    EXPECT_EQ(patched.value().revision, 2U);
    const auto stale = repository.saveRecipeState(id, recipe, 1);
    ASSERT_TRUE(stale.hasError());
    EXPECT_EQ(stale.error().code, types::ErrorCode::Conflict);
    const auto loaded = repository.loadRecipeState(id);
    ASSERT_TRUE(loaded.hasValue());
    ASSERT_TRUE(loaded.value().has_value());
    EXPECT_EQ(loaded.value()->recipe, patched.value().recipe);
}

TEST(LocalMaskCatalogTest, InvalidRecipeAndDatabaseFailureDoNotPartiallySaveEitherJson)
{
    QTemporaryDir directory;
    const auto path = QDir(directory.path()).filePath(QStringLiteral("atomic.db"));
    auto database = catalog::CatalogDatabase::open(path);
    ASSERT_TRUE(database.hasValue());
    const auto id = storeRecipePhoto(*database.value());
    catalog::CatalogDevelopRepository repository(*database.value());
    const auto original = makeRecipe();
    ASSERT_TRUE(repository.saveRecipeState(id, original, 0).hasValue());
    auto changed = original;
    changed.params.exposureEv = 2.0F;
    changed.localMasks.masks[0].exposureEv = std::numeric_limits<float>::quiet_NaN();
    const auto invalid = repository.saveRecipeState(id, changed, 1);
    ASSERT_TRUE(invalid.hasError());
    EXPECT_EQ(invalid.error().code, types::ErrorCode::InvalidArgument);
    changed.localMasks.masks[0].exposureEv = -1.0F;
    RecipeSqlConnection connection(path);
    ASSERT_TRUE(connection.database().isOpen());
    QSqlQuery trigger(connection.database());
    ASSERT_TRUE(trigger.exec(QStringLiteral("CREATE TRIGGER fail_recipe_write BEFORE UPDATE ON develop_params "
                                            "BEGIN SELECT RAISE(ABORT, 'injected recipe failure'); END")));
    const auto failed = repository.saveRecipeState(id, changed, 1);
    ASSERT_TRUE(failed.hasError());
    EXPECT_EQ(failed.error().code, types::ErrorCode::DatabaseError);
    const auto loaded = repository.loadRecipeState(id);
    ASSERT_TRUE(loaded.hasValue());
    ASSERT_TRUE(loaded.value().has_value());
    EXPECT_EQ(loaded.value()->recipe, original);
    EXPECT_EQ(loaded.value()->revision, 1U);
    ASSERT_TRUE(trigger.exec(QStringLiteral("DROP TRIGGER fail_recipe_write")));
}

TEST(LocalMaskCatalogTest, UnknownVersionKindAndMalformedStoredDataNeverFallBackToGlobalOnly)
{
    auto original = makeRecipe().localMasks;
    const auto encoded = catalog::encodeLocalMaskDocument(original);
    ASSERT_TRUE(encoded.hasValue());
    const auto object = QJsonDocument::fromJson(encoded.value().toUtf8()).object();
    auto future = object;
    future.insert(QStringLiteral("version"), 2);
    const auto unknownVersion = catalog::decodeLocalMaskDocument(QString::fromUtf8(QJsonDocument(future).toJson()));
    ASSERT_TRUE(unknownVersion.hasError());
    EXPECT_EQ(unknownVersion.error().code, types::ErrorCode::UnsupportedFormat);
    auto masks = object.value(QStringLiteral("masks")).toArray();
    auto mask = masks[0].toObject();
    auto shape = mask.value(QStringLiteral("geometry")).toObject();
    shape.insert(QStringLiteral("kind"), QStringLiteral("future-brush"));
    mask.insert(QStringLiteral("geometry"), shape);
    masks[0] = mask;
    future = object;
    future.insert(QStringLiteral("masks"), masks);
    const auto unknownKind = catalog::decodeLocalMaskDocument(QString::fromUtf8(QJsonDocument(future).toJson()));
    ASSERT_TRUE(unknownKind.hasError());
    EXPECT_EQ(unknownKind.error().code, types::ErrorCode::UnsupportedFormat);
    future = object;
    future.remove(QStringLiteral("sourceBasis"));
    EXPECT_TRUE(catalog::decodeLocalMaskDocument(QString::fromUtf8(QJsonDocument(future).toJson())).hasError());
    EXPECT_TRUE(catalog::decodeLocalMaskDocument(QStringLiteral("{invalid}")).hasError());
    EXPECT_TRUE(catalog::decodeLocalMaskDocument(QStringLiteral("{}")).hasError());
}

TEST(LocalMaskCatalogTest, LegacyWriteCannotEraseAConcurrentMaskCommit)
{
    QTemporaryDir directory;
    const auto path = QDir(directory.path()).filePath(QStringLiteral("race.db"));
    types::PhotoId id;
    {
        auto database = catalog::CatalogDatabase::open(path);
        ASSERT_TRUE(database.hasValue());
        id = storeRecipePhoto(*database.value());
        catalog::CatalogDevelopRepository repository(*database.value());
        ASSERT_TRUE(repository.saveParams(id, {}).hasValue());
    }
    std::barrier start(2);
    std::mutex startup;
    std::atomic_bool localSaved{false};
    std::atomic_bool globalSafe{false};
    {
        std::jthread local([&] {
            auto database = [&] {
                const std::lock_guard lock(startup);
                return catalog::CatalogDatabase::open(path);
            }();
            start.arrive_and_wait();
            if (database.hasError())
            {
                return;
            }
            catalog::CatalogDevelopRepository repository(*database.value());
            for (int attempt = 0; attempt < 4; ++attempt)
            {
                const auto loaded = repository.loadRecipeState(id);
                if (loaded.hasError() || !loaded.value().has_value())
                {
                    return;
                }
                auto recipe = loaded.value()->recipe;
                recipe.localMasks = makeRecipe().localMasks;
                const auto saved = repository.saveRecipeState(id, recipe, loaded.value()->revision);
                if (saved.hasValue())
                {
                    localSaved = true;
                    return;
                }
                if (saved.error().code != types::ErrorCode::Conflict)
                {
                    return;
                }
            }
        });
        std::jthread global([&] {
            auto database = [&] {
                const std::lock_guard lock(startup);
                return catalog::CatalogDatabase::open(path);
            }();
            start.arrive_and_wait();
            if (database.hasError())
            {
                return;
            }
            catalog::CatalogDevelopRepository repository(*database.value());
            types::DevelopParams params;
            params.exposureEv = 2.0F;
            const auto saved = repository.saveParams(id, params);
            globalSafe = saved.hasValue() || saved.error().code == types::ErrorCode::UnsupportedFormat;
        });
    }
    ASSERT_TRUE(localSaved);
    ASSERT_TRUE(globalSafe);
    auto reopened = catalog::CatalogDatabase::open(path);
    ASSERT_TRUE(reopened.hasValue());
    catalog::CatalogDevelopRepository repository(*reopened.value());
    const auto final = repository.loadRecipeState(id);
    ASSERT_TRUE(final.hasValue());
    ASSERT_TRUE(final.value().has_value());
    EXPECT_EQ(final.value()->recipe.localMasks, makeRecipe().localMasks);
}

TEST(LocalMaskCatalogTest, MigratesV11WithVerifiedBackupAndCanonicalEmptyLocalDocument)
{
    QTemporaryDir directory;
    const auto path = QDir(directory.path()).filePath(QStringLiteral("legacy.db"));
    types::PhotoId id;
    {
        auto database = catalog::CatalogDatabase::open(path);
        ASSERT_TRUE(database.hasValue());
        id = storeRecipePhoto(*database.value());
        catalog::CatalogDevelopRepository repository(*database.value());
        types::DevelopParams global;
        global.exposureEv = 0.75F;
        ASSERT_TRUE(repository.saveState(id, global, 0).hasValue());
    }
    {
        RecipeSqlConnection connection(path);
        QSqlQuery query(connection.database());
        ASSERT_TRUE(query.exec(QStringLiteral("ALTER TABLE develop_params DROP COLUMN local_masks_json")));
        ASSERT_TRUE(query.exec(QStringLiteral("UPDATE schema_version SET version = 11")));
    }
    auto migrated = catalog::CatalogDatabase::open(path);
    ASSERT_TRUE(migrated.hasValue());
    EXPECT_EQ(migrated.value()->schemaVersion().value(), 12);
    catalog::CatalogDevelopRepository repository(*migrated.value());
    const auto state = repository.loadRecipeState(id);
    ASSERT_TRUE(state.hasValue());
    ASSERT_TRUE(state.value().has_value());
    EXPECT_FLOAT_EQ(state.value()->recipe.params.exposureEv, 0.75F);
    EXPECT_EQ(state.value()->recipe.localMasks, types::LocalMaskDocument{});
    const auto backup = path + QStringLiteral(".v11-to-v12.bak");
    ASSERT_TRUE(QFileInfo::exists(backup));
    RecipeSqlConnection connection(backup, true);
    QSqlQuery query(connection.database());
    ASSERT_TRUE(query.exec(QStringLiteral("SELECT version FROM schema_version")));
    ASSERT_TRUE(query.next());
    EXPECT_EQ(query.value(0).toInt(), 11);
}

TEST(LocalMaskHistoryTest, InterleavesGlobalAndLocalOnOneStackAndBlocksInvisibleLegacyUndo)
{
    history::DevelopHistory history;
    const auto key = QStringLiteral("photo:1");
    EXPECT_EQ(history.selectRecipe(key, {}), types::DevelopRecipe{});
    auto global = types::DevelopParams{};
    global.exposureEv = 1.0F;
    ASSERT_TRUE(history.update(key, global));
    auto recipe = history.currentRecipe(key);
    recipe.localMasks = makeRecipe().localMasks;
    ASSERT_TRUE(history.updateRecipe(key, recipe));
    EXPECT_EQ(history.revision(key), 1U);
    EXPECT_EQ(history.localRevision(key), 1U);
    EXPECT_FALSE(history.canUndoGlobal(key));
    EXPECT_FALSE(history.undo(key).has_value());
    EXPECT_EQ(history.currentRecipe(key), recipe);
    global.exposureEv = 2.0F;
    ASSERT_TRUE(history.update(key, global));
    EXPECT_EQ(history.currentRecipe(key).localMasks, recipe.localMasks);
    ASSERT_TRUE(history.undo(key).has_value());
    EXPECT_EQ(history.currentRecipe(key), recipe);
    const auto localUndo = history.undoRecipe(key);
    ASSERT_TRUE(localUndo.has_value());
    EXPECT_TRUE(localUndo->localMasks.masks.empty());
    EXPECT_FLOAT_EQ(localUndo->params.exposureEv, 1.0F);
    EXPECT_EQ(history.revision(key), 3U);
    EXPECT_EQ(history.localRevision(key), 2U);
    EXPECT_FALSE(history.canRedoGlobal(key));
    EXPECT_FALSE(history.redo(key).has_value());
    const auto localRedo = history.redoRecipe(key);
    ASSERT_TRUE(localRedo.has_value());
    EXPECT_EQ(*localRedo, recipe);
    EXPECT_EQ(history.revision(key), 3U);
    EXPECT_EQ(history.localRevision(key), 3U);
}

}  // namespace
}  // namespace flexraw::core
