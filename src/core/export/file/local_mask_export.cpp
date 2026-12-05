#include "local_mask_export.h"

#include <algorithm>
#include <utility>
#include <vector>

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>

#include "develop_geometry_qt_adapter.h"
#include "export_qt_adapter.h"
#include "local_mask_document.h"
#include "local_mask_geometry.h"
#include "raster_source_qt_adapter.h"
#include "raw_file_reader.h"

namespace flexraw::core::export_
{

// 목적: decode 전 content와 decode/encode 뒤 metadata를 캡처 baseline에 대조
// 입력: 실제 path, trusted Catalog baseline, token과 hash 필요 여부
// 출력: 중간 결과를 성공으로 발행하지 않는 검증 결과
RasterExportResult validateLocalMaskExportSource(const QString& path,
                                                 const types::SourceReadBinding& binding,
                                                 const types::CancellationToken* cancellationToken,
                                                 bool verifyHash)
{
    const QFileInfo info(path);
    if (!types::hasSourceContentHash(binding.fingerprint) || !types::isValidSourceFingerprint(binding.fingerprint) ||
        QDir::cleanPath(info.absoluteFilePath()) != binding.sourcePath || !info.exists() || !info.isFile() ||
        info.size() != binding.fingerprint.sizeBytes ||
        info.lastModified().toMSecsSinceEpoch() != binding.fingerprint.modifiedAtMs)
    {
        return RasterExportResult::failure(
            {types::ErrorCode::Conflict, QStringLiteral("Local Export source differs from captured binding.")});
    }
    if (cancellationToken && cancellationToken->isCancellationRequested())
    {
        return RasterExportResult::failure({types::ErrorCode::Cancelled, QStringLiteral("Local Export cancelled.")});
    }
    if (!verifyHash)
    {
        return RasterExportResult::success({});
    }
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
    {
        return RasterExportResult::failure(
            {types::ErrorCode::PermissionDenied, QStringLiteral("Local Export source cannot be read.")});
    }
    QCryptographicHash hash(QCryptographicHash::Sha256);
    while (!file.atEnd())
    {
        if (cancellationToken && cancellationToken->isCancellationRequested())
        {
            return RasterExportResult::failure(
                {types::ErrorCode::Cancelled, QStringLiteral("Local Export cancelled.")});
        }
        const QByteArray chunk = file.read(1024 * 1024);
        if (chunk.isEmpty() && file.error() != QFileDevice::NoError)
        {
            return RasterExportResult::failure(
                {types::ErrorCode::PermissionDenied, QStringLiteral("Local Export source hash read failed.")});
        }
        hash.addData(chunk);
    }
    if (hash.result() != binding.fingerprint.sha256)
    {
        return RasterExportResult::failure(
            {types::ErrorCode::Conflict, QStringLiteral("Local Export source content hash differs from Catalog.")});
    }
    return validateLocalMaskExportSource(path, binding, cancellationToken, false);
}

// 목적: source-fixed mask의 basis와 실제 native decode를 대조한 뒤 C1 계산 실행
// 입력: owned full recipe와 source binding, 기존 출력 옵션
// 출력: 기존 metadata/encoding/atomic publication 경로의 결과
RasterExportResult writeLocalMaskImage(const types::FileDescriptor& source,
                                       const types::DevelopRecipe& recipe,
                                       const types::SourceReadBinding& binding,
                                       const QString& outputPath,
                                       const RasterExportOptions& options,
                                       const types::CancellationToken* cancellationToken,
                                       const export_::qt_adapter::DevelopComputeRunner& compute)
{
    if (develop::findLocalMaskDocumentValidationIssue(recipe.localMasks) || recipe.localMasks.masks.empty())
    {
        return RasterExportResult::failure(
            {types::ErrorCode::InvalidArgument, QStringLiteral("Local Export requires a valid nonempty document.")});
    }
    if (exportPathsReferToSameFile(source.path, outputPath))
    {
        return RasterExportResult::failure(
            {types::ErrorCode::Conflict, QStringLiteral("Export source and output refer to the same file.")});
    }
    const auto optionsResult = validateRasterExportOptions(options);
    if (optionsResult.hasError())
    {
        return optionsResult;
    }
    const auto validated = validateLocalMaskExportSource(source.path, binding, cancellationToken, true);
    if (validated.hasError())
    {
        return validated;
    }
    const auto& basis = *recipe.localMasks.sourceBasis;
    if (basis.sizeBytes != binding.fingerprint.sizeBytes ||
        !std::equal(basis.sha256->begin(),
                    basis.sha256->end(),
                    reinterpret_cast<const std::uint8_t*>(binding.fingerprint.sha256.constData())))
    {
        return RasterExportResult::failure(
            {types::ErrorCode::Conflict, QStringLiteral("Local Export mask basis differs from Catalog source.")});
    }
    QImage input;
    types::PixelSize full;
    std::uint8_t orientation = 0;
    if (source.kind == types::SupportedFileKind::Raw)
    {
        auto decoded = raw::decodeRawPreviewImage(source.path);
        if (decoded.hasError())
        {
            return RasterExportResult::failure(decoded.error());
        }
        const auto proof = raw::resolveRawSourceGeometry(decoded.value().raster);
        if (!proof)
        {
            return RasterExportResult::failure(
                {types::ErrorCode::UnsupportedFormat, QStringLiteral("RAW local source geometry is unverified.")});
        }
        full = {proof->width, proof->height};
        orientation = proof->sourceOrientation;
        auto converted = qt_adapter::consumeRawForRasterExport(std::move(decoded.value()));
        if (converted.hasError())
        {
            return RasterExportResult::failure(converted.error());
        }
        input = std::move(converted.value());
    }
    else if (source.kind == types::SupportedFileKind::RasterImage)
    {
        auto decoded = image::qt_adapter::decodeOrientedWorkingRaster(source.path, cancellationToken);
        if (decoded.hasError())
        {
            return RasterExportResult::failure(decoded.error());
        }
        full = decoded.value().fullGeometry;
        orientation = decoded.value().sourceOrientation;
        input = std::move(decoded.value().image);
    }
    else
    {
        return RasterExportResult::failure(
            {types::ErrorCode::UnsupportedFormat, QStringLiteral("Local Export source kind is unsupported.")});
    }
    const auto unchanged = validateLocalMaskExportSource(source.path, binding, cancellationToken, false);
    if (unchanged.hasError())
    {
        return unchanged;
    }
    if (basis.width != full.width || basis.height != full.height || basis.orientation != orientation ||
        input.width() != static_cast<int>(full.width) || input.height() != static_cast<int>(full.height))
    {
        return RasterExportResult::failure(
            {types::ErrorCode::Conflict, QStringLiteral("Local Export mask geometry differs from decoded source.")});
    }
    std::vector<develop::LocalExposureAdjustment> adjustments;
    for (const auto& mask : recipe.localMasks.masks)
    {
        const auto projected = geometry::projectLocalMaskGeometry(
            mask.geometry, basis.width, basis.height, recipe.params.rightAngleRotation);
        if (projected.hasError())
        {
            return RasterExportResult::failure(
                {types::ErrorCode::InvalidArgument, QStringLiteral("Local Export mask projection failed.")});
        }
        if (mask.enabled)
        {
            adjustments.push_back({projected.value(), mask.exposureEv});
        }
    }
    const auto canonical =
        geometry::resolveRightAngleOutputSize(full.width, full.height, recipe.params.rightAngleRotation);
    if (canonical.hasError())
    {
        return RasterExportResult::failure(
            {types::ErrorCode::InvalidArgument, QStringLiteral("Local Export rotation is invalid.")});
    }
    const auto plan =
        geometry::resolveGeometryPlan(canonical.value().width, canonical.value().height, recipe.params.crop, 0);
    if (plan.hasError())
    {
        return RasterExportResult::failure(
            {types::ErrorCode::InvalidArgument, QStringLiteral("Local Export crop is invalid.")});
    }
    const auto& region = plan.value().developRegion;
    auto developed = export_::qt_adapter::runDevelopCompute(compute, [&](int granted) {
        return geometry::qt_adapter::applyDevelopGeometryRegion(
            input, recipe.params, {0, 0, region.width, region.height}, adjustments, granted);
    });
    input = {};
    if (developed.hasError())
    {
        return RasterExportResult::failure(developed.error());
    }
    return writeRasterImage(developed.value(), outputPath, options, source.path, cancellationToken, &binding);
}

}  // namespace flexraw::core::export_
