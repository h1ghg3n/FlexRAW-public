#include "preview_cache.h"

#include <QBuffer>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImageReader>
#include <QImageWriter>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QStandardPaths>

#include <utility>
#include <cmath>
#include <limits>

namespace flexraw::core::preview {
namespace {

constexpr int CacheFormatVersion = 8;

struct CacheEntryPaths {
    QString imagePath;
    QString metadataPath;
    QString sourcePath;
    qint64 sourceModifiedMs{0};
    QString tierName;
    qint64 sourceSizeBytes{0};
};

// 목적: preview cache 처리 실패를 설명하는 CoreError 값 생성
// 입력: code: 오류 분류, message: 오류 설명
// 출력: 구조화된 CoreError 값
[[nodiscard]] types::CoreError makeError(types::ErrorCode code, QString message)
{
    return types::CoreError{
        code,
        std::move(message),
    };
}

// 목적: cache에 사용할 target 크기가 유효한지 확인
// 입력: targetSize: 요청된 최대 preview 크기
// 출력: 유효 여부
[[nodiscard]] bool isValidTargetSize(const QSize& targetSize)
{
    return targetSize.width() > 0 && targetSize.height() > 0;
}

// 목적: cache key 생성에 사용할 원본 파일 정보를 검증
// 입력: sourcePath: 확인할 원본 파일 경로
// 출력: 검증된 QFileInfo 또는 구조화된 오류
[[nodiscard]] types::Result<QFileInfo, types::CoreError> validateSourceFile(const QString& sourcePath)
{
    if (sourcePath.isEmpty()) {
        return types::Result<QFileInfo, types::CoreError>::failure(
            makeError(types::ErrorCode::InvalidArgument, QStringLiteral("Preview cache source path is empty.")));
    }

    const QFileInfo sourceInfo(QDir::cleanPath(sourcePath));

    if (!sourceInfo.exists()) {
        return types::Result<QFileInfo, types::CoreError>::failure(
            makeError(types::ErrorCode::NotFound, QStringLiteral("Preview cache source file does not exist.")));
    }

    if (!sourceInfo.isFile()) {
        return types::Result<QFileInfo, types::CoreError>::failure(
            makeError(types::ErrorCode::InvalidArgument, QStringLiteral("Preview cache source path is not a file.")));
    }

    return types::Result<QFileInfo, types::CoreError>::success(sourceInfo);
}

// 목적: preview 품질 단계를 cache directory 이름으로 변환
// 입력: tier: 변환할 preview 품질 단계
// 출력: cache directory 이름
[[nodiscard]] QString cacheTierName(PreviewCacheTier tier)
{
    switch (tier) {
    case PreviewCacheTier::Thumbnail:
        return QStringLiteral("thumbnail");
    case PreviewCacheTier::Standard:
        return QStringLiteral("standard");
    }

    return QStringLiteral("unknown");
}

// 목적: 원본 파일과 preview 요청을 고유한 cache entry 경로로 변환
// 입력: rootPath: cache root, sourceInfo: 검증된 원본 파일 정보, tier: preview 품질 단계, targetSize: 최대 크기
// 출력: image와 metadata의 cache 경로 및 검증 metadata
[[nodiscard]] CacheEntryPaths makeCacheEntry(
    const QString& rootPath,
    const QFileInfo& sourceInfo,
    PreviewCacheTier tier,
    const QSize& targetSize)
{
    const QString canonicalPath = sourceInfo.canonicalFilePath().isEmpty()
        ? sourceInfo.absoluteFilePath()
        : sourceInfo.canonicalFilePath();
    const QString tierName = cacheTierName(tier);
    const QByteArray keyData = QStringLiteral("%1\n%2\n%3x%4")
                                   .arg(canonicalPath, tierName)
                                   .arg(targetSize.width())
                                   .arg(targetSize.height())
                                   .toUtf8();
    const QString key = QString::fromLatin1(
        QCryptographicHash::hash(keyData, QCryptographicHash::Sha256).toHex());
    const QString entryDirectory = QDir(rootPath).filePath(tierName);

    return CacheEntryPaths{
        QDir(entryDirectory).filePath(key + QStringLiteral(".png")),
        QDir(entryDirectory).filePath(key + QStringLiteral(".json")),
        canonicalPath,
        sourceInfo.lastModified().toMSecsSinceEpoch(),
        tierName,
        sourceInfo.size(),
    };
}

// 목적: image와 metadata로 구성된 cache entry를 함께 삭제
// 입력: entry: 삭제할 cache entry 경로
// 출력: 없음
void removeCacheEntry(const CacheEntryPaths& entry)
{
    QFile::remove(entry.imagePath);
    QFile::remove(entry.metadataPath);
}

// 목적: 검증된 source grid를 cache의 별도 nested metadata로 투영
// 입력: optional full-frame grid
// 출력: grid object 또는 명시적 null
[[nodiscard]] QJsonValue sourceGridMetadata(const std::optional<PreviewSourceGrid>& grid)
{
    if (!grid)
    {
        return QJsonValue(QJsonValue::Null);
    }
    return QJsonObject{{QStringLiteral("fullWidth"), static_cast<int>(grid->orientedFullGeometry.width)},
                       {QStringLiteral("fullHeight"), static_cast<int>(grid->orientedFullGeometry.height)},
                       {QStringLiteral("proxyWidth"), static_cast<int>(grid->proxyGeometry.width)},
                       {QStringLiteral("proxyHeight"), static_cast<int>(grid->proxyGeometry.height)},
                       {QStringLiteral("orientation"), grid->sourceOrientation},
                       {QStringLiteral("orientationApplied"), grid->orientationApplied}};
}

// 목적: metadata가 현재 원본 파일과 preview 요청에 일치하는지 확인
// 입력: metadata: 읽어온 cache metadata, entry: 현재 요청의 cache entry 정보, targetSize: 최대 preview 크기
// 출력: metadata가 현재 cache 항목을 설명하면 true
[[nodiscard]] bool isCurrentMetadata(
    const QJsonObject& metadata,
    const CacheEntryPaths& entry,
    const QSize& targetSize)
{
    return metadata.value(QStringLiteral("formatVersion")).toInt() == CacheFormatVersion &&
           metadata.value(QStringLiteral("sourcePath")).toString() == entry.sourcePath &&
           metadata.value(QStringLiteral("sourceModifiedMs")).toString() == QString::number(entry.sourceModifiedMs) &&
           metadata.value(QStringLiteral("sourceSizeBytes")).toString() == QString::number(entry.sourceSizeBytes) &&
           metadata.value(QStringLiteral("tier")).toString() == entry.tierName &&
           metadata.value(QStringLiteral("targetWidth")).toInt() == targetSize.width() &&
           metadata.value(QStringLiteral("targetHeight")).toInt() == targetSize.height();
}

// 목적: entry를 생성할 때 검증한 source baseline만 JSON에 기록
// 입력: read admission을 통과한 optional binding
// 출력: canonical string metadata 또는 null
[[nodiscard]] QJsonValue sourceBindingMetadata(const std::optional<PreviewSourceBinding>& binding)
{
    if (!binding)
    {
        return QJsonValue(QJsonValue::Null);
    }
    return QJsonObject{{QStringLiteral("path"), binding->sourcePath},
                       {QStringLiteral("sizeBytes"), QString::number(binding->fingerprint.sizeBytes)},
                       {QStringLiteral("modifiedAtMs"), QString::number(binding->fingerprint.modifiedAtMs)},
                       {QStringLiteral("sha256"), QString::fromLatin1(binding->fingerprint.sha256.toHex())}};
}

// 목적: 현재 파일 fingerprint를 끌어오지 않고 cache 생성 당시 binding 복원
// 입력: 저장된 JSON value
// 출력: strict value invariant를 만족하는 baseline 또는 빈 값
[[nodiscard]] std::optional<PreviewSourceBinding> readSourceBinding(const QJsonValue& value)
{
    if (!value.isObject())
    {
        return std::nullopt;
    }
    const auto object = value.toObject();
    const QString size = object.value(QStringLiteral("sizeBytes")).toString();
    const QString modified = object.value(QStringLiteral("modifiedAtMs")).toString();
    const QString hash = object.value(QStringLiteral("sha256")).toString();
    bool sizeValid = false;
    bool modifiedValid = false;
    PreviewSourceBinding binding{
        object.value(QStringLiteral("path")).toString(),
        {size.toLongLong(&sizeValid), modified.toLongLong(&modifiedValid), QByteArray::fromHex(hash.toLatin1())}};
    if (!sizeValid || !modifiedValid || QString::number(binding.fingerprint.sizeBytes) != size ||
        QString::number(binding.fingerprint.modifiedAtMs) != modified ||
        QString::fromLatin1(binding.fingerprint.sha256.toHex()) != hash || !isValidPreviewSourceBinding(binding))
    {
        return std::nullopt;
    }
    return binding;
}

// 목적: cache entry를 설명하는 metadata JSON 생성
// 입력: entry: 저장할 cache entry 정보, targetSize: 최대 preview 크기
// 출력: JSON object 형태의 cache metadata
[[nodiscard]] QJsonObject makeMetadata(const CacheEntryPaths& entry,
                                       const QSize& targetSize,
                                       const std::optional<QSize>& sourceSize,
                                       const std::optional<PreviewSourceGrid>& sourceGrid,
                                       const std::optional<PreviewSourceBinding>& sourceBinding)
{
    return QJsonObject{
        {QStringLiteral("formatVersion"), CacheFormatVersion},
        {QStringLiteral("sourcePath"), entry.sourcePath},
        {QStringLiteral("sourceModifiedMs"), QString::number(entry.sourceModifiedMs)},
        {QStringLiteral("sourceSizeBytes"), QString::number(entry.sourceSizeBytes)},
        {QStringLiteral("tier"), entry.tierName},
        {QStringLiteral("targetWidth"), targetSize.width()},
        {QStringLiteral("targetHeight"), targetSize.height()},
        {QStringLiteral("sourceWidth"), sourceSize.has_value() ? sourceSize->width() : 0},
        {QStringLiteral("sourceHeight"), sourceSize.has_value() ? sourceSize->height() : 0},
        {QStringLiteral("sourceGrid"), sourceGridMetadata(sourceGrid)},
        {QStringLiteral("sourceBinding"), sourceBindingMetadata(sourceBinding)},
    };
}

// 목적: legacy size에도 grid와 같은 strict integer 규칙 사용
// 입력: positive integer JSON value
// 출력: 유효한 양수 int 또는 0
[[nodiscard]] int positiveInteger(const QJsonValue& value);

// 목적: cache metadata에 저장된 optional source pixel geometry 복원
// 입력: metadata: validation을 통과한 cache JSON
// 출력: 두 extent가 모두 양수이면 QSize, 아니면 빈 값
[[nodiscard]] std::optional<QSize> readSourceSize(const QJsonObject& metadata)
{
    const QSize sourceSize{
        positiveInteger(metadata.value(QStringLiteral("sourceWidth"))),
        positiveInteger(metadata.value(QStringLiteral("sourceHeight"))),
    };
    return sourceSize.width() > 0 && sourceSize.height() > 0 ? std::optional<QSize>{sourceSize} : std::nullopt;
}

// 목적: JSON의 정수 field를 절삭이나 문자열 coercion 없이 읽기
// 입력: positive integer여야 하는 JSON value
// 출력: 유효한 양수 int 또는 0 sentinel
[[nodiscard]] int positiveInteger(const QJsonValue& value)
{
    const double number = value.toDouble();
    return value.isDouble() && std::isfinite(number) && number > 0 && number <= std::numeric_limits<int>::max() &&
                   std::floor(number) == number
               ? static_cast<int>(number)
               : 0;
}

// 목적: cache의 source grid를 strict positive integer와 적용 상태로 복원
// 입력: cache metadata
// 출력: 유효한 grid 또는 absent/invalid를 나타내는 빈 값
[[nodiscard]] std::optional<PreviewSourceGrid> readSourceGrid(const QJsonObject& metadata)
{
    const auto object = metadata.value(QStringLiteral("sourceGrid")).toObject();
    const int width = positiveInteger(object.value(QStringLiteral("fullWidth")));
    const int height = positiveInteger(object.value(QStringLiteral("fullHeight")));
    const int proxyWidth = positiveInteger(object.value(QStringLiteral("proxyWidth")));
    const int proxyHeight = positiveInteger(object.value(QStringLiteral("proxyHeight")));
    const int orientation = positiveInteger(object.value(QStringLiteral("orientation")));
    if (width <= 0 || height <= 0 || proxyWidth <= 0 || proxyHeight <= 0 || orientation <= 0 || orientation > 8)
    {
        return std::nullopt;
    }
    const PreviewSourceGrid grid{{static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height)},
                                 {static_cast<std::uint32_t>(proxyWidth), static_cast<std::uint32_t>(proxyHeight)},
                                 static_cast<std::uint8_t>(orientation),
                                 object.value(QStringLiteral("orientationApplied")).toBool()};
    return isValidPreviewSourceGrid(grid, grid.proxyGeometry) ? std::optional{grid} : std::nullopt;
}

// 목적: grid와 legacy size가 실제 Qt raster를 함께 설명하는지 검사
// 입력: grid, optional source size와 실제 image
// 출력: signed extent 변환과 sampling provenance가 유효하면 true
[[nodiscard]] bool gridMatchesImage(const PreviewSourceGrid& grid,
                                    const std::optional<QSize>& sourceSize,
                                    const QImage& image)
{
    return grid.orientedFullGeometry.width <= static_cast<std::uint32_t>(std::numeric_limits<int>::max()) &&
           grid.orientedFullGeometry.height <= static_cast<std::uint32_t>(std::numeric_limits<int>::max()) &&
           isValidPreviewSourceGrid(
               grid, {static_cast<std::uint32_t>(image.width()), static_cast<std::uint32_t>(image.height())}) &&
           sourceSize &&
           *sourceSize == QSize(static_cast<int>(grid.orientedFullGeometry.width),
                                static_cast<int>(grid.orientedFullGeometry.height));
}

} // namespace

// 목적: 설정 UI가 없을 때 사용할 기본 preview cache root 경로 반환
// 입력: 없음
// 출력: 사용자 writable directory 아래 preview cache root 경로
QString defaultPreviewCacheRoot()
{
    QString rootPath = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);

    if (rootPath.isEmpty()) {
        rootPath = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    }

    if (rootPath.isEmpty()) {
        rootPath = QDir::tempPath();
    }

    return QDir(rootPath).filePath(QStringLiteral("Flexraw/preview-cache"));
}

// 목적: 명시된 root directory를 사용하는 preview cache 초기화
// 입력: rootPath: thumbnail과 standard preview를 저장할 root directory
// 출력: 초기화된 preview cache 객체
PreviewCache::PreviewCache(QString rootPath)
    : m_rootPath(QDir::cleanPath(std::move(rootPath)))
{
}

// 목적: 원본 파일과 target 크기에 일치하는 유효한 preview cache 항목 조회
// 입력: sourcePath: 원본 파일 경로, tier: preview 품질 단계, targetSize: 최대 preview 크기
// 출력: cache hit 여부와 QImage 또는 구조화된 오류
PreviewCacheLookupResult PreviewCache::load(const QString& sourcePath,
                                            PreviewCacheTier tier,
                                            const QSize& targetSize,
                                            std::optional<PreviewSourceBinding> expectedBinding) const
{
    if (m_rootPath.isEmpty() || !isValidTargetSize(targetSize)) {
        return PreviewCacheLookupResult::failure(
            makeError(types::ErrorCode::InvalidArgument, QStringLiteral("Preview cache arguments are invalid.")));
    }

    const types::Result<QFileInfo, types::CoreError> sourceInfo = validateSourceFile(sourcePath);

    if (sourceInfo.hasError()) {
        return PreviewCacheLookupResult::failure(sourceInfo.error());
    }

    const auto validatedBinding = validatePreviewSourceBinding(sourcePath, expectedBinding);
    if (validatedBinding.hasError())
    {
        return PreviewCacheLookupResult::failure(validatedBinding.error());
    }
    const CacheEntryPaths entry = makeCacheEntry(m_rootPath, sourceInfo.value(), tier, targetSize);

    if (!QFile::exists(entry.imagePath) && !QFile::exists(entry.metadataPath)) {
        return PreviewCacheLookupResult::success({});
    }

    QFile metadataFile(entry.metadataPath);

    if (!metadataFile.open(QIODevice::ReadOnly)) {
        removeCacheEntry(entry);
        return PreviewCacheLookupResult::success({});
    }

    const QJsonDocument metadata = QJsonDocument::fromJson(metadataFile.readAll());

    if (!metadata.isObject() || !isCurrentMetadata(metadata.object(), entry, targetSize)) {
        removeCacheEntry(entry);
        return PreviewCacheLookupResult::success({});
    }

    QImageReader imageReader(entry.imagePath);
    const QImage image = imageReader.read();
    const auto grid = readSourceGrid(metadata.object());
    const auto sourceSize = readSourceSize(metadata.object());
    const auto gridValue = metadata.object().value(QStringLiteral("sourceGrid"));
    const auto bindingValue = metadata.object().value(QStringLiteral("sourceBinding"));
    const auto binding = readSourceBinding(bindingValue);

    if (image.isNull() || (tier == PreviewCacheTier::Standard && !grid) ||
        (!gridValue.isNull() && !gridValue.isUndefined() && !grid) ||
        (grid && !gridMatchesImage(*grid, sourceSize, image)) ||
        (!bindingValue.isNull() && !bindingValue.isUndefined() && !binding))
    {
        removeCacheEntry(entry);
        return PreviewCacheLookupResult::success({});
    }

    if (expectedBinding && binding != expectedBinding)
    {
        return PreviewCacheLookupResult::success({});
    }
    const auto afterRead = validatePreviewSourceBinding(sourcePath, expectedBinding);
    if (afterRead.hasError())
    {
        return PreviewCacheLookupResult::failure(afterRead.error());
    }
    return PreviewCacheLookupResult::success({true, image, sourceSize, grid, binding});
}

// 목적: 원본 파일의 현재 mtime에 연결된 preview image를 cache에 원자적으로 저장
// 입력: sourcePath: 원본 파일 경로, tier: preview 품질 단계, targetSize: 최대 preview 크기, image: 저장할 preview
// 출력: 성공 표식 또는 구조화된 오류
PreviewCacheStoreResult PreviewCache::store(const QString& sourcePath,
                                            PreviewCacheTier tier,
                                            const QSize& targetSize,
                                            const QImage& image,
                                            std::optional<QSize> sourceSize,
                                            std::optional<PreviewSourceGrid> sourceGrid,
                                            std::optional<PreviewSourceBinding> sourceBinding) const
{
    if (m_rootPath.isEmpty() || !isValidTargetSize(targetSize) || image.isNull()
        || (sourceSize.has_value() && !sourceSize->isValid())
        || (sourceGrid && !gridMatchesImage(*sourceGrid, sourceSize, image))) {
        return PreviewCacheStoreResult::failure(
            makeError(types::ErrorCode::InvalidArgument, QStringLiteral("Preview cache arguments are invalid.")));
    }

    const types::Result<QFileInfo, types::CoreError> sourceInfo = validateSourceFile(sourcePath);

    if (sourceInfo.hasError()) {
        return PreviewCacheStoreResult::failure(sourceInfo.error());
    }

    const auto validatedBinding = validatePreviewSourceBinding(sourcePath, sourceBinding);
    if (validatedBinding.hasError())
    {
        return PreviewCacheStoreResult::failure(validatedBinding.error());
    }
    if (tier == PreviewCacheTier::Standard && !sourceGrid) {
        return PreviewCacheStoreResult::success({});
    }

    const CacheEntryPaths entry = makeCacheEntry(m_rootPath, sourceInfo.value(), tier, targetSize);
    const QString entryDirectory = QFileInfo(entry.imagePath).absolutePath();

    if (!QDir().mkpath(entryDirectory)) {
        return PreviewCacheStoreResult::failure(
            makeError(types::ErrorCode::PermissionDenied, QStringLiteral("Unable to create preview cache directory.")));
    }

    QByteArray imageData;
    QBuffer imageBuffer(&imageData);
    QImageWriter imageWriter(&imageBuffer, "PNG");

    if (!imageBuffer.open(QIODevice::WriteOnly) || !imageWriter.write(image)) {
        return PreviewCacheStoreResult::failure(
            makeError(
                types::ErrorCode::DecodeFailed,
                QStringLiteral("Unable to encode preview cache image: %1").arg(imageWriter.errorString())));
    }

    QSaveFile imageFile(entry.imagePath);

    if (!imageFile.open(QIODevice::WriteOnly) || imageFile.write(imageData) != imageData.size()
        || !imageFile.commit()) {
        return PreviewCacheStoreResult::failure(
            makeError(types::ErrorCode::PermissionDenied, QStringLiteral("Unable to write preview cache image.")));
    }

    QSaveFile metadataFile(entry.metadataPath);
    const QByteArray metadata = QJsonDocument(makeMetadata(entry, targetSize, sourceSize, sourceGrid, sourceBinding))
                                    .toJson(QJsonDocument::Compact);

    if (!metadataFile.open(QIODevice::WriteOnly) || metadataFile.write(metadata) != metadata.size()
        || !metadataFile.commit()) {
        QFile::remove(entry.imagePath);
        return PreviewCacheStoreResult::failure(
            makeError(types::ErrorCode::PermissionDenied, QStringLiteral("Unable to write preview cache metadata.")));
    }

    const auto afterWrite = validatePreviewSourceBinding(sourcePath, sourceBinding);
    if (afterWrite.hasError())
    {
        removeCacheEntry(entry);
        return PreviewCacheStoreResult::failure(afterWrite.error());
    }
    return PreviewCacheStoreResult::success({});
}

} // namespace flexraw::core::preview
