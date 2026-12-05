#include "thumbnail_preview.h"

#include <cstdint>
#include <limits>
#include <span>
#include <utility>

#include <QImage>
#include <QImageIOHandler>

#include "raster_source_qt_adapter.h"

namespace flexraw::core::preview {
namespace {

// 목적: preview 변환 실패를 설명하는 CoreError 값 생성
// 입력: code: 오류 분류, message: 오류 설명
// 출력: 구조화된 CoreError 값
[[nodiscard]] types::CoreError makeError(types::ErrorCode code, QString message)
{
    return types::CoreError{
        code,
        std::move(message),
    };
}

// 목적: preview target 크기가 유효한지 확인
// 입력: targetSize: 요청된 최대 preview 크기
// 출력: 유효 여부
[[nodiscard]] bool isValidTargetSize(const QSize& targetSize)
{
    return targetSize.width() > 0 && targetSize.height() > 0;
}

// 목적: 압축된 JPEG 또는 JPEG XL thumbnail 데이터를 QImage로 decode
// 입력: thumbnail: 압축된 이미지 데이터를 보유한 RAW thumbnail
// 출력: decode된 QImage 값 또는 구조화된 오류
[[nodiscard]] ThumbnailPreviewResult decodeCompressedThumbnail(const raw::RawThumbnail& thumbnail)
{
    if (thumbnail.data.isEmpty()) {
        return ThumbnailPreviewResult::failure(
            makeError(types::ErrorCode::DecodeFailed, QStringLiteral("Embedded thumbnail data is empty.")));
    }

    const QImage image = QImage::fromData(thumbnail.data);

    if (image.isNull()) {
        return ThumbnailPreviewResult::failure(
            makeError(types::ErrorCode::DecodeFailed, QStringLiteral("Unable to decode embedded thumbnail data.")));
    }

    return ThumbnailPreviewResult::success(image);
}

// 목적: LibRaw bitmap thumbnail 데이터를 소유하는 QImage로 복사
// 입력: thumbnail: bitmap 형식의 RAW thumbnail 데이터
// 출력: 독립된 QImage 값 또는 구조화된 오류
[[nodiscard]] ThumbnailPreviewResult copyBitmapThumbnail(const raw::RawThumbnail& thumbnail)
{
    if (thumbnail.width <= 0 || thumbnail.height <= 0 || thumbnail.channelCount <= 0) {
        return ThumbnailPreviewResult::failure(
            makeError(
                types::ErrorCode::DecodeFailed,
                QStringLiteral("Embedded bitmap thumbnail dimensions are invalid.")));
    }

    if (thumbnail.bitsPerChannel != 8) {
        return ThumbnailPreviewResult::failure(
            makeError(
                types::ErrorCode::DecodeFailed,
                QStringLiteral("Embedded bitmap thumbnail bit depth is unsupported.")));
    }

    QImage::Format format = QImage::Format_Invalid;

    switch (thumbnail.channelCount) {
    case 1:
        format = QImage::Format_Grayscale8;
        break;
    case 3:
        format = QImage::Format_RGB888;
        break;
    case 4:
        format = QImage::Format_RGBA8888;
        break;
    default:
        return ThumbnailPreviewResult::failure(
            makeError(
                types::ErrorCode::DecodeFailed,
                QStringLiteral("Embedded bitmap thumbnail channel count is unsupported.")));
    }

    const qsizetype width = thumbnail.width;
    const qsizetype height = thumbnail.height;
    const qsizetype channelCount = thumbnail.channelCount;
    const qsizetype maximumSize = std::numeric_limits<qsizetype>::max();

    if (width > maximumSize / channelCount) {
        return ThumbnailPreviewResult::failure(
            makeError(
                types::ErrorCode::DecodeFailed,
                QStringLiteral("Embedded bitmap thumbnail row size is too large.")));
    }

    const qsizetype bytesPerLine = width * channelCount;

    if (bytesPerLine > maximumSize / height || bytesPerLine > std::numeric_limits<int>::max()) {
        return ThumbnailPreviewResult::failure(
            makeError(types::ErrorCode::DecodeFailed, QStringLiteral("Embedded bitmap thumbnail size is too large.")));
    }

    const qsizetype requiredSize = bytesPerLine * height;

    if (thumbnail.data.size() < requiredSize) {
        return ThumbnailPreviewResult::failure(
            makeError(types::ErrorCode::DecodeFailed, QStringLiteral("Embedded bitmap thumbnail data is incomplete.")));
    }

    const QImage borrowedImage(
        reinterpret_cast<const uchar*>(thumbnail.data.constData()),
        thumbnail.width,
        thumbnail.height,
        static_cast<int>(bytesPerLine),
        format);
    const QImage image = borrowedImage.copy();

    if (image.isNull()) {
        return ThumbnailPreviewResult::failure(
            makeError(
                types::ErrorCode::DecodeFailed,
                QStringLiteral("Unable to create embedded bitmap thumbnail image.")));
    }

    return ThumbnailPreviewResult::success(image);
}

// 목적: source image를 target 크기를 넘지 않도록 downscale
// 입력: image: 원본 preview 이미지, targetSize: 허용할 최대 preview 크기
// 출력: 원본 또는 downscale된 QImage 값
[[nodiscard]] QImage downscalePreview(const QImage& image, const QSize& targetSize)
{
    if (image.width() <= targetSize.width() && image.height() <= targetSize.height()) {
        return image;
    }

    return image.scaled(targetSize, Qt::KeepAspectRatio, Qt::SmoothTransformation);
}

// 목적: decoded RAW raster에 남은 source orientation을 반영한 full pixel geometry 계산
// 입력: image: decoded raster와 pending orientation을 가진 RAW preview
// 출력: orientation 적용 후 양수 width와 height
[[nodiscard]] QSize orientedRawSourceSize(const raw::RawPreviewImage& image)
{
    const bool quarterTurn = image.raster.pendingOrientation() == raw::RawPreviewOrientation::Rotate90Clockwise
        || image.raster.pendingOrientation() == raw::RawPreviewOrientation::Rotate90CounterClockwise;
    const std::uint32_t width = quarterTurn ? image.raster.height() : image.raster.width();
    const std::uint32_t height = quarterTurn ? image.raster.width() : image.raster.height();
    return {static_cast<int>(width), static_cast<int>(height)};
}

// 목적: Raster의 pixel 변환과 provenance를 같은 decoder observation에서 생성
// 입력: raster file과 optional downscale target
// 출력: 실제 적용한 EXIF orientation/full grid 또는 typed 오류
PreviewSourceImageResult loadRasterSourceWithGrid(const types::FileDescriptor& file, std::optional<QSize> target)
{
    if (file.kind != types::SupportedFileKind::RasterImage || (target && !isValidTargetSize(*target)))
    {
        return PreviewSourceImageResult::failure(
            makeError(types::ErrorCode::InvalidArgument, QStringLiteral("Raster preview request is invalid.")));
    }
    const auto decoded = image::qt_adapter::decodeOrientedWorkingRaster(file.path);
    if (decoded.hasError())
    {
        return PreviewSourceImageResult::failure(decoded.error());
    }
    const auto& source = decoded.value();
    const QSize full{static_cast<int>(source.fullGeometry.width), static_cast<int>(source.fullGeometry.height)};
    const QImage image = target ? downscalePreview(source.image, *target) : source.image;
    const PreviewSourceGrid grid{
        source.fullGeometry,
        {static_cast<std::uint32_t>(image.width()), static_cast<std::uint32_t>(image.height())},
        source.sourceOrientation,
        true};
    return PreviewSourceImageResult::success({image, full, grid});
}

} // namespace

// 목적: LibRaw thumbnail 데이터를 UI가 표시할 QImage로 변환하고 필요 시 downscale
// 입력: thumbnail: LibRaw에서 추출한 thumbnail 데이터, targetSize: 최대 preview 크기
// 출력: QImage 값 또는 구조화된 오류
ThumbnailPreviewResult createThumbnailPreview(const raw::RawThumbnail& thumbnail, const QSize& targetSize)
{
    if (!isValidTargetSize(targetSize)) {
        return ThumbnailPreviewResult::failure(
            makeError(types::ErrorCode::InvalidArgument, QStringLiteral("Preview target size must be positive.")));
    }

    ThumbnailPreviewResult decodedImage = ThumbnailPreviewResult::failure(
        makeError(types::ErrorCode::DecodeFailed, QStringLiteral("Embedded thumbnail format is unsupported.")));

    switch (thumbnail.format) {
    case raw::ThumbnailFormat::Jpeg:
    case raw::ThumbnailFormat::JpegXl:
        decodedImage = decodeCompressedThumbnail(thumbnail);
        break;
    case raw::ThumbnailFormat::Bitmap:
        decodedImage = copyBitmapThumbnail(thumbnail);
        break;
    }

    if (decodedImage.hasError()) {
        return ThumbnailPreviewResult::failure(decodedImage.error());
    }

    const QImage orientedImage = raw::applyRawPreviewOrientation(decodedImage.value(), thumbnail.orientation);
    return ThumbnailPreviewResult::success(downscalePreview(orientedImage, targetSize));
}

// 목적: LibRaw full decode bitmap을 UI가 표시할 QImage로 변환하고 필요 시 downscale
// 입력: image: LibRaw가 현상한 bitmap 이미지, targetSize: 최대 preview 크기
// 출력: QImage 값 또는 구조화된 오류
ThumbnailPreviewResult createStandardRawPreview(const raw::RawPreviewImage& image, const QSize& targetSize)
{
    const std::span<const std::uint8_t> bytes = image.raster.bytes();
    const raw::RawThumbnail bitmap{
        QByteArray::fromRawData(reinterpret_cast<const char*>(bytes.data()), static_cast<qsizetype>(bytes.size())),
        raw::ThumbnailFormat::Bitmap,
        static_cast<int>(image.raster.width()),
        static_cast<int>(image.raster.height()),
        static_cast<int>(image.raster.channelCount()),
        8,
    };

    const ThumbnailPreviewResult preview = createThumbnailPreview(bitmap, targetSize);
    if (preview.hasError()) {
        return preview;
    }

    return ThumbnailPreviewResult::success(
        raw::applyRawPreviewOrientation(preview.value(), image.raster.pendingOrientation()));
}

// 목적: pixel 변환을 유지하면서 원본 orientation과 full proxy mapping을 전달
// 입력: 기존 decoded RAW 값과 target 크기
// 출력: source grid를 포함한 Preview source; unknown flip은 grid를 비워 legacy 표시만 허용
PreviewSourceImageResult createStandardRawPreviewSource(const raw::RawPreviewImage& image, const QSize& targetSize)
{
    const auto preview = createStandardRawPreview(image, targetSize);
    if (preview.hasError())
    {
        return PreviewSourceImageResult::failure(preview.error());
    }
    const auto full = orientedRawSourceSize(image);
    const auto proof = raw::resolveRawSourceGeometry(image.raster);
    std::optional<PreviewSourceGrid> grid;
    if (proof)
    {
        grid = PreviewSourceGrid{
            {proof->width, proof->height},
            {static_cast<std::uint32_t>(preview.value().width()), static_cast<std::uint32_t>(preview.value().height())},
            proof->sourceOrientation,
            true};
        if (!isValidPreviewSourceGrid(*grid, grid->proxyGeometry))
        {
            grid.reset();
        }
    }
    return PreviewSourceImageResult::success({preview.value(), full, grid});
}

// 목적: RAW 파일의 embedded thumbnail을 추출해 UI용 QImage preview 생성
// 입력: filePath: 열 RAW 파일 경로, targetSize: 최대 preview 크기
// 출력: QImage 값 또는 구조화된 오류
ThumbnailPreviewResult loadRawThumbnailPreview(const QString& filePath, const QSize& targetSize)
{
    if (!isValidTargetSize(targetSize)) {
        return ThumbnailPreviewResult::failure(
            makeError(types::ErrorCode::InvalidArgument, QStringLiteral("Preview target size must be positive.")));
    }

    const raw::RawThumbnailResult thumbnail = raw::extractEmbeddedThumbnail(filePath);

    if (thumbnail.hasError()) {
        return ThumbnailPreviewResult::failure(thumbnail.error());
    }

    return createThumbnailPreview(thumbnail.value(), targetSize);
}

// 목적: RAW 파일을 표준 preview 품질로 full decode해 UI용 QImage 생성
// 입력: filePath: 열 RAW 파일 경로, targetSize: 최대 preview 크기
// 출력: QImage 값 또는 구조화된 오류
ThumbnailPreviewResult loadStandardRawPreview(const QString& filePath, const QSize& targetSize)
{
    if (!isValidTargetSize(targetSize)) {
        return ThumbnailPreviewResult::failure(
            makeError(types::ErrorCode::InvalidArgument, QStringLiteral("Preview target size must be positive.")));
    }

    const raw::RawPreviewImageResult image = raw::decodeRawPreviewImage(filePath);

    if (image.hasError()) {
        return ThumbnailPreviewResult::failure(image.error());
    }

    return createStandardRawPreview(image.value(), targetSize);
}

// 목적: catalog 파일 종류에 맞는 lightweight preview를 생성
// 입력: file: preview를 생성할 지원 파일 정보, targetSize: 최대 preview 크기
// 출력: QImage 값 또는 구조화된 오류
ThumbnailPreviewResult loadFilePreview(const types::FileDescriptor& file, const QSize& targetSize)
{
    if (!isValidTargetSize(targetSize)) {
        return ThumbnailPreviewResult::failure(
            makeError(types::ErrorCode::InvalidArgument, QStringLiteral("Preview target size must be positive.")));
    }

    if (file.kind == types::SupportedFileKind::Raw) {
        return loadRawThumbnailPreview(file.path, targetSize);
    }

    if (file.kind != types::SupportedFileKind::RasterImage) {
        return ThumbnailPreviewResult::failure(
            makeError(types::ErrorCode::UnsupportedFormat, QStringLiteral("Preview file format is unsupported.")));
    }

    const auto source = loadRasterSourceWithGrid(file, targetSize);
    return source.hasError() ? ThumbnailPreviewResult::failure(source.error())
                             : ThumbnailPreviewResult::success(source.value().image);
}

// 목적: standard RAW preview와 source orientation 적용 후 full pixel geometry를 함께 생성
// 입력: filePath: 열 RAW 파일 경로, targetSize: 최대 preview 크기
// 출력: downscale된 image와 full source 크기 또는 구조화된 오류
PreviewSourceImageResult loadStandardRawPreviewSource(const QString& filePath, const QSize& targetSize)
{
    if (!isValidTargetSize(targetSize)) {
        return PreviewSourceImageResult::failure(
            makeError(types::ErrorCode::InvalidArgument, QStringLiteral("Preview target size must be positive.")));
    }

    const raw::RawPreviewImageResult decoded = raw::decodeRawPreviewImage(filePath);
    if (decoded.hasError()) {
        return PreviewSourceImageResult::failure(decoded.error());
    }

    const PreviewSourceImageResult preview = createStandardRawPreviewSource(decoded.value(), targetSize);
    if (preview.hasError()) {
        return PreviewSourceImageResult::failure(preview.error());
    }
    return preview;
}

// 목적: catalog 파일의 preview와 정확히 확인 가능한 source pixel geometry를 함께 생성
// 입력: file: preview를 생성할 지원 파일 정보, targetSize: 최대 preview 크기
// 출력: downscale된 image와 optional source 크기 또는 구조화된 오류
PreviewSourceImageResult loadFilePreviewSource(const types::FileDescriptor& file, const QSize& targetSize)
{
    if (file.kind == types::SupportedFileKind::RasterImage)
    {
        return loadRasterSourceWithGrid(file, targetSize);
    }
    const ThumbnailPreviewResult preview = loadFilePreview(file, targetSize);
    if (preview.hasError()) {
        return PreviewSourceImageResult::failure(preview.error());
    }

    return PreviewSourceImageResult::success({preview.value(), std::nullopt});
}

// 목적: bounded source-detail processing을 위해 file의 orientation 적용 full raster를 transient decode
// 입력: file: full-resolution decode할 지원 file 정보
// 출력: downscale하지 않은 image와 정확한 source 크기 또는 구조화된 오류
PreviewSourceImageResult loadFullFilePreviewSource(const types::FileDescriptor& file)
{
    if (file.kind == types::SupportedFileKind::Raw)
    {
        const raw::RawPreviewImageResult decoded = raw::decodeRawPreviewImage(file.path);
        if (decoded.hasError())
        {
            return PreviewSourceImageResult::failure(decoded.error());
        }

        const QSize rasterSize{
            static_cast<int>(decoded.value().raster.width()),
            static_cast<int>(decoded.value().raster.height()),
        };
        const PreviewSourceImageResult preview = createStandardRawPreviewSource(decoded.value(), rasterSize);
        if (preview.hasError())
        {
            return PreviewSourceImageResult::failure(preview.error());
        }
        return preview;
    }

    if (file.kind != types::SupportedFileKind::RasterImage)
    {
        return PreviewSourceImageResult::failure(
            makeError(types::ErrorCode::UnsupportedFormat, QStringLiteral("Preview file format is unsupported.")));
    }

    return loadRasterSourceWithGrid(file, std::nullopt);
}

// 목적: verified raster source를 Standard target에 맞게 생성
// 입력: raster descriptor와 target
// 출력: full outer edges를 나타내는 proxy/grid
PreviewSourceImageResult loadStandardRasterPreviewSource(const types::FileDescriptor& file, const QSize& targetSize)
{
    return loadRasterSourceWithGrid(file, targetSize);
}

// 목적: verified raster source를 native Detail용으로 생성
// 입력: raster descriptor
// 출력: full oriented raster/grid
PreviewSourceImageResult loadFullRasterPreviewSource(const types::FileDescriptor& file)
{
    return loadRasterSourceWithGrid(file, std::nullopt);
}

} // namespace flexraw::core::preview
