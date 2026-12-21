#include "export_pipeline.h"

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <memory>
#include <numeric>
#include <optional>
#include <system_error>
#include <type_traits>
#include <unordered_set>
#include <utility>
#include <vector>

#include <QDir>
#include <QFileInfo>
#include <QImageReader>
#include <QMutex>
#include <QMutexLocker>
#include <QSet>
#include <QThread>
#include <QThreadPool>
#include <QtConcurrentMap>

#include "catalog_database.h"
#include "catalog_develop_repository.h"
#include "catalog_photo_repository.h"
#include "compute_permit_pool.h"
#include "develop_geometry_qt_adapter.h"
#include "develop_validation_adapter.h"
#include "export.h"
#include "folder_scanner.h"
#include "local_mask_document.h"
#include "local_mask_export.h"
#include "path_identity_service.h"
#include "raster_source_qt_adapter.h"
#include "raw_processing.h"

namespace flexraw::core::orchestration
{
namespace
{

constexpr int DefaultMaximumBatchWorkers = 4;

using export_::qt_adapter::DevelopComputeRunner;

// 목적: Local geometry/Develop 호출 동안에만 공유 CPU lease 보유
// 입력: pool — optional Runtime budget, token — 이 item의 cooperative cancellation
// 출력: encode/publication 전에 lease를 반환하는 동기 callback
DevelopComputeRunner makeDevelopRunner(ComputePermitPool* pool, types::CancellationToken token)
{
    if (!pool)
    {
        return {};
    }
    return [pool, token](const export_::qt_adapter::DevelopComputeWork& work) {
        auto lease = pool->acquireUpTo(1, 1, token, ComputeWorkload::LocalExport);
        if (!lease)
        {
            return develop::DevelopImageResult::failure(
                {types::ErrorCode::Cancelled, QStringLiteral("Export compute acquisition cancelled.")});
        }
        return work(lease->permitCount());
    };
}

// 목적: export pipeline 내부 오류를 project-owned CoreError로 생성
// 입력: code: 오류 분류, message: technical 상세 message
// 출력: 구성된 CoreError 값
[[nodiscard]] types::CoreError makeError(types::ErrorCode code, QString message)
{
    return {code, std::move(message)};
}

// 목적: cooperative cancellation 상태를 project-owned CoreError로 생성
// 입력: 없음
// 출력: Orchestrator가 terminal cancellation으로 처리할 오류
[[nodiscard]] types::CoreError makeCancelledError()
{
    return makeError(types::ErrorCode::Cancelled, QStringLiteral("Export pipeline cancellation requested."));
}

// 목적: cooperative cancellation로 중단된 pipeline 결과 생성
// 입력: 없음
// 출력: Orchestrator가 cancellation terminal event로 처리할 오류
[[nodiscard]] ExportPipelineResult makeCancelledResult()
{
    return ExportPipelineResult::failure(makeCancelledError());
}

// 목적: 한 source의 성공 결과를 상세 report item으로 생성
// 입력: sourcePath: 입력 파일 경로, outputPath: 생성된 절대 출력 경로
// 출력: 성공 상태 ExportItemResult
[[nodiscard]] ExportItemResult makeSucceededItem(QString sourcePath, QString outputPath)
{
    return {std::move(sourcePath), std::move(outputPath), true, {}};
}

// 목적: 한 source의 실패 결과를 상세 report item으로 생성
// 입력: sourcePath/outputPath: 요청 경로, error: domain 또는 준비 단계 오류
// 출력: 실패 상태 ExportItemResult
[[nodiscard]] ExportItemResult makeFailedItem(QString sourcePath, QString outputPath, types::CoreError error)
{
    return {std::move(sourcePath), std::move(outputPath), false, std::move(error)};
}

// 목적: existing path는 canonical, 미생성 output은 case-preserving absolute 기준 보조 key 생성
// 입력: path: 준비된 source 또는 output 경로
// 출력: separator만 정규화하고 leaf 대소문자는 유지한 path key
[[nodiscard]] QString preparedPathKey(const QString& path)
{
    const QFileInfo fileInfo(QDir::cleanPath(path));
    const QString canonicalPath = fileInfo.canonicalFilePath();
    const QString comparablePath = canonicalPath.isEmpty() ? fileInfo.absoluteFilePath() : canonicalPath;
    return QDir::cleanPath(QDir::fromNativeSeparators(comparablePath));
}

// 목적: canonical path key만으로 구분할 수 없는 hard-link identity 비교 필요 여부 확인
// 입력: path: 존재하는지와 hard-link count를 조회할 경로
// 출력: 둘 이상의 directory entry가 같은 file identity를 공유하면 true
[[nodiscard]] bool hasMultipleHardLinks(const QString& path)
{
    const QFileInfo fileInfo(QDir::cleanPath(path));
    if (!fileInfo.exists())
    {
        return false;
    }
    std::error_code error;
    const std::uintmax_t linkCount = std::filesystem::hard_link_count(fileInfo.filesystemAbsoluteFilePath(), error);
    return !error && linkCount > 1U;
}

// 목적: 준비된 source/output의 OS별 prospective path key를 실행 전 검증
// 입력: items: absolute source/output 목록, pathIdentityService: parent identity와 name policy provider
// 출력: key unavailable 또는 output 충돌이면 오류, 모두 구분 가능하면 빈 값
[[nodiscard]] std::optional<types::CoreError> validateTransientPathKeys(
    const QVector<PreparedExportItem>& items, const platform::IPathIdentityService& pathIdentityService)
{
    std::unordered_set<std::string> sourceKeys;
    sourceKeys.reserve(static_cast<std::size_t>(items.size()));
    for (const PreparedExportItem& item : items)
    {
        const std::optional<platform::TransientPathKey> key =
            pathIdentityService.comparisonKey(QFileInfo(item.request.source.path).filesystemAbsoluteFilePath());
        if (!key.has_value())
        {
            return makeError(types::ErrorCode::Unknown, QStringLiteral("Export source path identity is unavailable."));
        }
        sourceKeys.insert(key->bytes);
    }

    std::unordered_set<std::string> outputKeys;
    outputKeys.reserve(static_cast<std::size_t>(items.size()));
    for (const PreparedExportItem& item : items)
    {
        const std::optional<platform::TransientPathKey> key =
            pathIdentityService.comparisonKey(QFileInfo(item.request.outputPath).filesystemAbsoluteFilePath());
        if (!key.has_value())
        {
            return makeError(types::ErrorCode::Unknown, QStringLiteral("Export output path identity is unavailable."));
        }
        if (!outputKeys.insert(key->bytes).second)
        {
            return makeError(types::ErrorCode::Conflict, QStringLiteral("Export output paths must be unique."));
        }
        if (sourceKeys.contains(key->bytes))
        {
            return makeError(types::ErrorCode::Conflict,
                             QStringLiteral("An export output path conflicts with an export source path."));
        }
    }
    return std::nullopt;
}

// 목적: 준비된 item 전체에서 output 중복과 output-to-source file 충돌 검증
// 입력: items: absolute source와 output이 확정된 immutable export item 목록
// 출력: 충돌이 없으면 빈 error, 원본 보존을 위반하면 Conflict
[[nodiscard]] std::optional<types::CoreError> validatePreparedPathSet(
    const QVector<PreparedExportItem>& items, const platform::IPathIdentityService& pathIdentityService)
{
    if (const std::optional<types::CoreError> error = validateTransientPathKeys(items, pathIdentityService);
        error.has_value())
    {
        return error;
    }

    QSet<QString> sourcePathKeys;
    for (const PreparedExportItem& item : items)
    {
        sourcePathKeys.insert(preparedPathKey(item.request.source.path));
    }

    QSet<QString> outputPathKeys;
    for (qsizetype outputIndex = 0; outputIndex < items.size(); ++outputIndex)
    {
        const QString& outputPath = items.at(outputIndex).request.outputPath;
        const QString outputPathKey = preparedPathKey(outputPath);
        if (outputPathKeys.contains(outputPathKey))
        {
            return makeError(types::ErrorCode::Conflict, QStringLiteral("Export output paths must be unique."));
        }
        outputPathKeys.insert(outputPathKey);
        if (sourcePathKeys.contains(outputPathKey))
        {
            return makeError(types::ErrorCode::Conflict,
                             QStringLiteral("An export output path conflicts with an export source path."));
        }
        if (!hasMultipleHardLinks(outputPath))
        {
            continue;
        }
        for (qsizetype priorOutputIndex = 0; priorOutputIndex < outputIndex; ++priorOutputIndex)
        {
            if (export_::exportPathsReferToSameFile(outputPath, items.at(priorOutputIndex).request.outputPath))
            {
                return makeError(types::ErrorCode::Conflict, QStringLiteral("Export output paths must be unique."));
            }
        }
        for (const PreparedExportItem& sourceItem : items)
        {
            if (export_::exportPathsReferToSameFile(outputPath, sourceItem.request.source.path))
            {
                return makeError(types::ErrorCode::Conflict,
                                 QStringLiteral("An export output path conflicts with an export source path."));
            }
        }
    }
    return std::nullopt;
}

// 목적: raster source를 sRGB working image로 decode하고 optional develop state 적용
// 입력: request: source, output, develop state와 encoding option
// 출력: item 단위 성공 또는 실패 상세 결과
[[nodiscard]] ExportItemResult exportRasterFile(const ExportFileRequest& request,
                                                const types::CancellationToken& cancellationToken,
                                                const DevelopComputeRunner& compute)
{
    if (request.source.path.isEmpty() || request.source.path != request.source.path.trimmed())
    {
        return makeFailedItem(request.source.path,
                              request.outputPath,
                              makeError(types::ErrorCode::InvalidArgument,
                                        QStringLiteral("Raster export input path contains outer whitespace.")));
    }
    const QFileInfo inputInfo(QDir::cleanPath(request.source.path));
    if (!inputInfo.exists())
    {
        return makeFailedItem(
            request.source.path,
            request.outputPath,
            makeError(types::ErrorCode::NotFound, QStringLiteral("Raster export input file does not exist.")));
    }

    if (!inputInfo.isFile() || !inputInfo.isReadable())
    {
        return makeFailedItem(
            request.source.path,
            request.outputPath,
            makeError(types::ErrorCode::PermissionDenied, QStringLiteral("Raster export input file is not readable.")));
    }

    auto decoded = image::qt_adapter::decodeOrientedWorkingRaster(inputInfo.absoluteFilePath(), &cancellationToken);
    if (decoded.hasError())
    {
        return makeFailedItem(request.source.path, request.outputPath, decoded.error());
    }
    QImage sourceImage = std::move(decoded.value().image);

    if (request.developParams.has_value())
    {
        const develop::DevelopImageResult developed = export_::qt_adapter::runDevelopCompute(compute, [&](int granted) {
            return geometry::qt_adapter::applyDevelopGeometry(sourceImage, *request.developParams, granted);
        });
        if (developed.hasError())
        {
            return makeFailedItem(request.source.path, request.outputPath, developed.error());
        }
        sourceImage = developed.value();
    }

    const export_::RasterExportResult exported = export_::writeRasterImage(
        sourceImage, request.outputPath, request.options, inputInfo.absoluteFilePath(), &cancellationToken);
    if (exported.hasError())
    {
        return makeFailedItem(request.source.path, request.outputPath, exported.error());
    }

    return makeSucceededItem(inputInfo.absoluteFilePath(), QFileInfo(request.outputPath).absoluteFilePath());
}

// 목적: RAW source에 resolved develop state를 적용해 raster file 생성
// 입력: request: source, output과 encoding option, params: catalog 또는 caller에서 확정된 develop state
// 출력: item 단위 성공 또는 실패 상세 결과
[[nodiscard]] ExportItemResult exportRawFile(const ExportFileRequest& request,
                                             const types::DevelopParams& params,
                                             const types::CancellationToken& cancellationToken,
                                             const DevelopComputeRunner& compute)
{
    const export_::RasterExportResult exported = export_::writeRawImage(
        request.source.path, params, request.outputPath, request.options, &cancellationToken, compute);
    if (exported.hasError())
    {
        return makeFailedItem(request.source.path, request.outputPath, exported.error());
    }

    return makeSucceededItem(QFileInfo(request.source.path).absoluteFilePath(),
                             QFileInfo(request.outputPath).absoluteFilePath());
}

// Prepare 이후 실행이 Catalog를 다시 조회하지 않도록 recipe와 source baseline을 함께 소유합니다.
struct ResolvedExportRecipe
{
    types::DevelopRecipe recipe;
    std::optional<types::SourceReadBinding> binding;
    bool applyDevelop{false};
};
using ResolvedExportRecipeResult = types::Result<ResolvedExportRecipe, types::CoreError>;

// 목적: 전체 저장 recipe와 caller snapshot을 한 번 해석하고 source baseline을 캡처
// 입력: file request, optional 열린 Catalog; 실행 중 Catalog 재조회 없음
// 출력: immutable recipe/binding 또는 typed 오류
[[nodiscard]] ResolvedExportRecipeResult resolveDevelopParams(const ExportFileRequest& request,
                                                              catalog::CatalogDatabase* database)
{
    if (request.developParams && request.recipeOverride)
    {
        return ResolvedExportRecipeResult::failure(
            makeError(types::ErrorCode::InvalidArgument, QStringLiteral("Export overrides are mutually exclusive.")));
    }
    ResolvedExportRecipe resolved;
    resolved.applyDevelop = request.source.kind == types::SupportedFileKind::Raw || request.recipeOverride ||
                            request.developParams || !request.catalogPath.isEmpty();
    if (database != nullptr)
    {
        catalog::CatalogPhotoRepository photos(*database);
        const auto photo = photos.findBySourcePath(QFileInfo(request.source.path).absoluteFilePath());
        if (photo.hasError())
        {
            return ResolvedExportRecipeResult::failure(photo.error());
        }
        if (!photo.value())
        {
            if (!request.developParams && !request.recipeOverride &&
                !request.useDefaultDevelopParamsWhenCatalogPhotoMissing)
            {
                return ResolvedExportRecipeResult::failure(makeError(
                    types::ErrorCode::NotFound, QStringLiteral("Export source is not registered in Catalog.")));
            }
        }
        else
        {
            catalog::CatalogDevelopRepository repository(*database);
            const auto stored = repository.loadRecipeState(photo.value()->id);
            if (stored.hasError())
            {
                return ResolvedExportRecipeResult::failure(stored.error());
            }
            if (stored.value())
            {
                resolved.recipe = stored.value()->recipe;
                resolved.applyDevelop = true;
            }
            if (photo.value()->sourceState == catalog::SourceBindingState::Available &&
                types::hasSourceContentHash(photo.value()->fingerprint))
            {
                resolved.binding = types::SourceReadBinding{QFileInfo(request.source.path).absoluteFilePath(),
                                                            photo.value()->fingerprint};
            }
        }
    }
    if (request.recipeOverride)
    {
        resolved.recipe = *request.recipeOverride;
    }
    else if (request.developParams)
    {
        resolved.recipe.params = *request.developParams;
    }
    const auto validated = develop::validateDevelopParams(resolved.recipe.params);
    if (validated.hasError())
    {
        return ResolvedExportRecipeResult::failure(validated.error());
    }
    if (develop::findLocalMaskDocumentValidationIssue(resolved.recipe.localMasks))
    {
        return ResolvedExportRecipeResult::failure(
            makeError(types::ErrorCode::InvalidArgument, QStringLiteral("Export local mask document is invalid.")));
    }
    if (!resolved.recipe.localMasks.masks.empty() && !resolved.binding)
    {
        return ResolvedExportRecipeResult::failure(makeError(
            types::ErrorCode::Conflict, QStringLiteral("Local Export requires a verified Catalog source binding.")));
    }
    return ResolvedExportRecipeResult::success(std::move(resolved));
}

// 목적: 단일 file request의 Catalog open과 전체 recipe 조회를 직렬화
// 입력: immutable override와 shared Catalog lock
// 출력: 실행용 전체 recipe/source binding 또는 오류
[[nodiscard]] ResolvedExportRecipeResult resolveFileDevelopParams(const ExportFileRequest& request,
                                                                  QMutex& catalogAccessMutex)
{
    if (request.catalogPath.isEmpty())
    {
        return resolveDevelopParams(request, nullptr);
    }
    QMutexLocker lock(&catalogAccessMutex);
    auto opened = catalog::CatalogDatabase::open(request.catalogPath);
    if (opened.hasError())
    {
        return ResolvedExportRecipeResult::failure(opened.error());
    }
    return resolveDevelopParams(request, opened.value().get());
}

// 목적: 단일 file request의 develop state를 worker 실행 전에 확정
// 입력: request: source/output/catalog 값, catalogAccessMutex: shared catalog lock, cancellationToken: 취소 상태
// 출력: resolved immutable item 하나 또는 cancellation 오류
[[nodiscard]] ExportPreparationResult prepareFileRequest(const ExportFileRequest& request,
                                                         QMutex& catalogAccessMutex,
                                                         const types::CancellationToken& cancellationToken)
{
    if (cancellationToken.isCancellationRequested())
    {
        return ExportPreparationResult::failure(makeCancelledError());
    }

    const export_::RasterExportPathResult outputPath = export_::validateRasterExportPath(request.outputPath);
    if (outputPath.hasError())
    {
        return ExportPreparationResult::failure(outputPath.error());
    }

    PreparedExportItem item{request, {}};
    item.request.source.path = QFileInfo(QDir::cleanPath(request.source.path)).absoluteFilePath();
    item.request.outputPath = outputPath.value();
    if (export_::exportPathsReferToSameFile(item.request.source.path, item.request.outputPath))
    {
        return ExportPreparationResult::failure(makeError(
            types::ErrorCode::Conflict, QStringLiteral("Export source and output paths refer to the same file.")));
    }
    if (request.source.kind == types::SupportedFileKind::Raw || !request.catalogPath.isEmpty() ||
        request.recipeOverride || request.developParams)
    {
        const auto params = resolveFileDevelopParams(request, catalogAccessMutex);
        if (params.hasError())
        {
            item.preparationError = params.error();
        }
        else
        {
            item.request.catalogPath.clear();
            if (params.value().applyDevelop)
            {
                item.request.developParams = params.value().recipe.params;
                item.request.recipeOverride = params.value().recipe;
            }
            item.sourceBinding = params.value().binding;
        }
    }

    PreparedExport prepared;
    prepared.items.push_back(std::move(item));
    return ExportPreparationResult::success(std::move(prepared));
}

// 목적: 아래 immutable item 실행 leaf를 legacy single-file convenience 경로에서 재사용
// 입력: prepared item과 cooperative token
// 출력: typed item 결과
[[nodiscard]] ExportItemResult executePreparedItem(const PreparedExportItem& item,
                                                   const types::CancellationToken& cancellationToken,
                                                   const DevelopComputeRunner& compute);

// 목적: 한 file request를 decode, develop, encode 순서로 실행하고 progress 집계
// 입력: request: 단일 file 요청, cancellationToken: 중단 상태, progress: callback, catalogAccessMutex: catalog lock
// 출력: item 하나의 상세 report 또는 cancellation 오류
[[nodiscard]] ExportPipelineResult executeFileRequest(const ExportFileRequest& request,
                                                      const types::CancellationToken& cancellationToken,
                                                      const ExportProgressCallback& progress,
                                                      QMutex& catalogAccessMutex,
                                                      const platform::IPathIdentityService& pathIdentityService,
                                                      const DevelopComputeRunner& compute)
{
    if (progress)
    {
        progress({0, 1, 0, 0, request.source.path});
    }

    if (cancellationToken.isCancellationRequested())
    {
        return makeCancelledResult();
    }

    PreparedExportItem pathItem{request, {}};
    pathItem.request.source.path = QFileInfo(QDir::cleanPath(request.source.path)).absoluteFilePath();
    pathItem.request.outputPath = QFileInfo(QDir::cleanPath(request.outputPath)).absoluteFilePath();
    if (const std::optional<types::CoreError> error =
            validatePreparedPathSet(QVector<PreparedExportItem>{pathItem}, pathIdentityService);
        error.has_value())
    {
        return ExportPipelineResult::failure(*error);
    }

    const auto preparation = prepareFileRequest(request, catalogAccessMutex, cancellationToken);
    if (preparation.hasError())
    {
        return ExportPipelineResult::failure(preparation.error());
    }
    std::optional<ExportItemResult> item =
        executePreparedItem(preparation.value().items.front(), cancellationToken, compute);

    if (cancellationToken.isCancellationRequested())
    {
        return makeCancelledResult();
    }

    ExportReport report;
    report.totalCount = 1;
    report.succeededCount = item->succeeded ? 1 : 0;
    report.failedCount = item->succeeded ? 0 : 1;
    report.items.push_back(std::move(*item));
    if (progress)
    {
        progress({1, 1, report.succeededCount, report.failedCount, report.items.constFirst().sourcePath});
    }
    return ExportPipelineResult::success(std::move(report));
}

// 목적: 명시적 file request 목록의 develop state를 item scheduling 전에 확정
// 입력: request: source/output intent 목록, cancellationToken: 중단 상태, catalogAccessMutex: shared catalog lock
// 출력: 원래 순서를 보존한 immutable item 목록 또는 cancellation 오류
[[nodiscard]] ExportPreparationResult prepareItemListRequest(const ExportItemListRequest& request,
                                                             const types::CancellationToken& cancellationToken,
                                                             QMutex& catalogAccessMutex,
                                                             const platform::IPathIdentityService& pathIdentityService)
{
    PreparedExport prepared;
    prepared.items.reserve(request.items.size());
    for (const ExportFileRequest& requestItem : request.items)
    {
        const ExportPreparationResult itemResult =
            prepareFileRequest(requestItem, catalogAccessMutex, cancellationToken);
        if (itemResult.hasError())
        {
            return itemResult;
        }
        prepared.items.push_back(itemResult.value().items.constFirst());
    }
    if (const std::optional<types::CoreError> error = validatePreparedPathSet(prepared.items, pathIdentityService);
        error.has_value())
    {
        return ExportPreparationResult::failure(*error);
    }
    return ExportPreparationResult::success(std::move(prepared));
}

// 목적: 준비된 item을 RAW 또는 raster processing leaf로 실행하는 뒤쪽 helper 선언
// 입력: item: resolved export intent, cancellationToken: cooperative cancellation 상태
// 출력: item 단위 성공 또는 실패 상세 결과
[[nodiscard]] ExportItemResult executePreparedItem(const PreparedExportItem& item,
                                                   const types::CancellationToken& cancellationToken,
                                                   const DevelopComputeRunner& compute);

// 목적: 명시적 file request 목록을 synchronous compatibility 경로에서 순서대로 실행
// 입력: request: item 목록, cancellationToken: 중단 상태, progress: 누적 callback, catalogAccessMutex: lock
// 출력: 모든 item의 성공·실패 report 또는 준비·cancellation 오류
[[nodiscard]] ExportPipelineResult executeItemListRequest(const ExportItemListRequest& request,
                                                          const types::CancellationToken& cancellationToken,
                                                          const ExportProgressCallback& progress,
                                                          QMutex& catalogAccessMutex,
                                                          const platform::IPathIdentityService& pathIdentityService,
                                                          const DevelopComputeRunner& compute)
{
    const ExportPreparationResult preparation =
        prepareItemListRequest(request, cancellationToken, catalogAccessMutex, pathIdentityService);
    if (preparation.hasError())
    {
        return ExportPipelineResult::failure(preparation.error());
    }

    const QVector<PreparedExportItem>& items = preparation.value().items;
    ExportReport report;
    report.totalCount = static_cast<int>(items.size());
    if (progress)
    {
        progress({0, report.totalCount, 0, 0, {}});
    }
    for (const PreparedExportItem& item : items)
    {
        if (cancellationToken.isCancellationRequested())
        {
            return makeCancelledResult();
        }
        ExportItemResult result = executePreparedItem(item, cancellationToken, compute);
        if (cancellationToken.isCancellationRequested())
        {
            return makeCancelledResult();
        }
        result.succeeded ? ++report.succeededCount : ++report.failedCount;
        report.items.push_back(std::move(result));
        if (progress)
        {
            progress({static_cast<int>(report.items.size()),
                      report.totalCount,
                      report.succeededCount,
                      report.failedCount,
                      item.request.source.path});
        }
    }
    return ExportPipelineResult::success(std::move(report));
}

// 목적: output format에 대응하는 batch file 확장자 반환
// 입력: format: raster output format
// 출력: 점을 제외한 lower-case 확장자
[[nodiscard]] QString outputExtension(export_::RasterExportFormat format)
{
    switch (format)
    {
    case export_::RasterExportFormat::Jpeg:
        return QStringLiteral("jpg");
    case export_::RasterExportFormat::Png:
        return QStringLiteral("png");
    case export_::RasterExportFormat::Tiff:
        return QStringLiteral("tiff");
    }

    return {};
}

// 목적: batch source 이름과 원본 확장자를 보존하는 flat output 경로 생성
// 입력: source: 입력 file descriptor, outputFolder: 검증된 출력 folder, format: 출력 format
// 출력: batch item의 output file 경로
[[nodiscard]] QString makeBatchOutputPath(const types::FileDescriptor& source,
                                          const QDir& outputFolder,
                                          export_::RasterExportFormat format)
{
    const QFileInfo sourceInfo(source.path);
    const QString outputName = QStringLiteral("%1-%2.%3")
                                   .arg(sourceInfo.completeBaseName(), sourceInfo.suffix().toLower())
                                   .arg(outputExtension(format));
    return outputFolder.filePath(outputName);
}

// 목적: batch worker 수를 machine logical CPU와 item 수 범위로 제한
// 입력: requestedWorkerCount: 0이면 안정적인 기본값, itemCount: 처리할 전체 file 수
// 출력: 1 이상 itemCount 이하의 worker 수
[[nodiscard]] int resolveBatchWorkerCount(int requestedWorkerCount, int itemCount)
{
    const int availableWorkers = std::max(1, QThread::idealThreadCount());
    const int configuredWorkers = requestedWorkerCount > 0 ? std::min(requestedWorkerCount, availableWorkers)
                                                           : std::min(DefaultMaximumBatchWorkers, availableWorkers);
    return std::max(1, std::min(configuredWorkers, itemCount));
}

// 목적: batch item별 output 경로와 RAW develop state를 worker 실행 전에 준비
// 입력: entries: scan 결과, request: option, outputFolder: 출력 folder, catalogAccessMutex: catalog lock
// 출력: 병렬 worker가 thread-affine database 없이 처리할 immutable item 목록
[[nodiscard]] QVector<PreparedExportItem> prepareBatchItems(const QVector<catalog::CatalogEntry>& entries,
                                                            const ExportBatchRequest& request,
                                                            const QDir& outputFolder,
                                                            QMutex& catalogAccessMutex,
                                                            const types::CancellationToken& cancellationToken)
{
    std::unique_ptr<QMutexLocker<QMutex>> catalogLock;
    catalog::CatalogDatabasePtr database;
    std::optional<types::CoreError> catalogError;
    if (!request.catalogPath.isEmpty())
    {
        catalogLock = std::make_unique<QMutexLocker<QMutex>>(&catalogAccessMutex);
        auto opened = catalog::CatalogDatabase::open(request.catalogPath);
        if (opened.hasError())
        {
            catalogError = opened.error();
        }
        else
        {
            database = std::move(opened.value());
        }
    }
    QVector<PreparedExportItem> items;
    items.reserve(entries.size());
    for (const auto& entry : entries)
    {
        if (cancellationToken.isCancellationRequested())
        {
            break;
        }
        PreparedExportItem item{{entry.file,
                                 makeBatchOutputPath(entry.file, outputFolder, request.options.format),
                                 {},
                                 request.developParams,
                                 request.options},
                                {}};
        // 미등록 Raster는 기존 folder scan의 default 처리 의미를 유지합니다.
        item.request.useDefaultDevelopParamsWhenCatalogPhotoMissing = entry.file.kind != types::SupportedFileKind::Raw;
        if (catalogError)
        {
            item.preparationError = *catalogError;
        }
        else
        {
            const auto resolved = resolveDevelopParams(item.request, database.get());
            if (resolved.hasError())
            {
                item.preparationError = resolved.error();
            }
            else
            {
                if (resolved.value().applyDevelop)
                {
                    item.request.developParams = resolved.value().recipe.params;
                    item.request.recipeOverride = resolved.value().recipe;
                }
                item.sourceBinding = resolved.value().binding;
            }
        }
        items.push_back(std::move(item));
    }
    return items;
}

// 목적: 검증된 nonempty recipe를 기존 저장 leaf에 전달하고 item 결과 조립
// 입력: immutable prepared recipe/binding과 cooperative token
// 출력: mask 계산/저장 성공 또는 typed item failure
[[nodiscard]] ExportItemResult executeLocalMaskItem(const PreparedExportItem& item,
                                                    const types::CancellationToken& cancellationToken,
                                                    const DevelopComputeRunner& compute)
{
    if (!item.sourceBinding)
    {
        return makeFailedItem(item.request.source.path,
                              item.request.outputPath,
                              makeError(types::ErrorCode::Conflict, QStringLiteral("Local Export binding is absent.")));
    }
    const auto result = export_::writeLocalMaskImage(item.request.source,
                                                     *item.request.recipeOverride,
                                                     *item.sourceBinding,
                                                     item.request.outputPath,
                                                     item.request.options,
                                                     &cancellationToken,
                                                     compute);
    return result.hasError() ? makeFailedItem(item.request.source.path, item.request.outputPath, result.error())
                             : makeSucceededItem(item.request.source.path, item.request.outputPath);
}

// 목적: 준비된 batch item 하나를 해당 RAW 또는 raster domain pipeline에 전달
// 입력: item: source/output/develop 준비값, options: 공통 encoding option
// 출력: item 단위 성공 또는 실패 상세 결과
[[nodiscard]] ExportItemResult executePreparedItem(const PreparedExportItem& item,
                                                   const types::CancellationToken& cancellationToken,
                                                   const DevelopComputeRunner& compute)
{
    if (item.preparationError.has_value())
    {
        return makeFailedItem(item.request.source.path, item.request.outputPath, *item.preparationError);
    }

    if (item.request.recipeOverride && !item.request.recipeOverride->localMasks.masks.empty())
    {
        return executeLocalMaskItem(item, cancellationToken, compute);
    }

    if (item.request.source.kind == types::SupportedFileKind::Raw)
    {
        return exportRawFile(
            item.request, item.request.developParams.value_or(types::DevelopParams{}), cancellationToken, compute);
    }
    return exportRasterFile(item.request, cancellationToken, compute);
}

// 목적: folder scan, output validation과 item별 develop state를 실행 전 준비
// 입력: request: batch 설정, cancellationToken: 중단 상태, catalogAccessMutex: shared catalog lock
// 출력: immutable item 목록 또는 scan/output/cancellation 오류
[[nodiscard]] ExportPreparationResult prepareBatchRequest(const ExportBatchRequest& request,
                                                          const types::CancellationToken& cancellationToken,
                                                          QMutex& catalogAccessMutex,
                                                          const platform::IPathIdentityService& pathIdentityService)
{
    if (cancellationToken.isCancellationRequested())
    {
        return ExportPreparationResult::failure(makeCancelledError());
    }

    const catalog::CatalogScanResult scannedEntries = catalog::scanFolder(request.inputFolderPath);
    if (scannedEntries.hasError())
    {
        return ExportPreparationResult::failure(scannedEntries.error());
    }

    const QFileInfo outputFolderInfo(QDir::cleanPath(request.outputFolderPath));
    if (!outputFolderInfo.exists() || !outputFolderInfo.isDir() || !outputFolderInfo.isWritable())
    {
        return ExportPreparationResult::failure(
            makeError(types::ErrorCode::PermissionDenied,
                      QStringLiteral("Batch export output folder is unavailable or not writable.")));
    }

    const QVector<catalog::CatalogEntry>& entries = scannedEntries.value();
    if (entries.size() > static_cast<qsizetype>(std::numeric_limits<int>::max()))
    {
        return ExportPreparationResult::failure(makeError(
            types::ErrorCode::InvalidArgument, QStringLiteral("Batch export file count exceeds the supported range.")));
    }

    PreparedExport prepared;
    if (!entries.isEmpty())
    {
        const QDir outputFolder(outputFolderInfo.absoluteFilePath());
        prepared.items = prepareBatchItems(entries, request, outputFolder, catalogAccessMutex, cancellationToken);
    }
    if (cancellationToken.isCancellationRequested())
    {
        return ExportPreparationResult::failure(makeCancelledError());
    }
    if (const std::optional<types::CoreError> error = validatePreparedPathSet(prepared.items, pathIdentityService);
        error.has_value())
    {
        return ExportPreparationResult::failure(*error);
    }
    return ExportPreparationResult::success(std::move(prepared));
}

// 목적: folder scan과 file 단위 bounded 병렬 처리로 batch export 수행
// 입력: request: batch 설정, cancellationToken: 중단 상태, progress: callback, catalogAccessMutex: catalog lock
// 출력: 모든 처리 item의 상세 report 또는 준비 단계/cancellation 오류
[[nodiscard]] ExportPipelineResult executeBatchRequest(const ExportBatchRequest& request,
                                                       const types::CancellationToken& cancellationToken,
                                                       const ExportProgressCallback& progress,
                                                       QMutex& catalogAccessMutex,
                                                       const platform::IPathIdentityService& pathIdentityService,
                                                       const DevelopComputeRunner& compute)
{
    const ExportPreparationResult preparation =
        prepareBatchRequest(request, cancellationToken, catalogAccessMutex, pathIdentityService);
    if (preparation.hasError())
    {
        return ExportPipelineResult::failure(preparation.error());
    }

    const QVector<PreparedExportItem>& preparedItems = preparation.value().items;
    const int totalCount = static_cast<int>(preparedItems.size());
    if (progress)
    {
        progress({0, totalCount, 0, 0, {}});
    }
    if (preparedItems.isEmpty())
    {
        return ExportPipelineResult::success({});
    }

    if (cancellationToken.isCancellationRequested())
    {
        return makeCancelledResult();
    }

    std::vector<int> indices(static_cast<std::size_t>(totalCount));
    std::iota(indices.begin(), indices.end(), 0);
    std::vector<ExportItemResult> itemResults(static_cast<std::size_t>(totalCount));
    int completedCount = 0;
    int succeededCount = 0;
    int failedCount = 0;
    QMutex resultMutex;
    QThreadPool workerPool;
    workerPool.setMaxThreadCount(resolveBatchWorkerCount(request.workerCount, totalCount));

    QtConcurrent::blockingMap(&workerPool, indices, [&](const int index) {
        if (cancellationToken.isCancellationRequested())
        {
            return;
        }

        const PreparedExportItem& preparedItem = preparedItems.at(index);
        ExportItemResult item = executePreparedItem(preparedItem, cancellationToken, compute);
        if (cancellationToken.isCancellationRequested())
        {
            return;
        }

        {
            QMutexLocker lock(&resultMutex);
            itemResults[static_cast<std::size_t>(index)] = std::move(item);
            ++completedCount;
            if (itemResults[static_cast<std::size_t>(index)].succeeded)
            {
                ++succeededCount;
            }
            else
            {
                ++failedCount;
            }
            if (progress)
            {
                progress({completedCount, totalCount, succeededCount, failedCount, preparedItem.request.source.path});
            }
        }
    });

    if (cancellationToken.isCancellationRequested())
    {
        return makeCancelledResult();
    }

    ExportReport report;
    report.totalCount = totalCount;
    report.succeededCount = succeededCount;
    report.failedCount = failedCount;
    report.items.reserve(totalCount);
    for (ExportItemResult& item : itemResults)
    {
        report.items.push_back(std::move(item));
    }
    return ExportPipelineResult::success(std::move(report));
}

}  // namespace

// 목적: OS별 prospective path 비교 service를 사용하는 file-backed export pipeline 조립
// 입력: pathIdentityService: pipeline보다 오래 살아야 하는 Platform dependency
// 출력: source/output 충돌을 실행 전에 판정하는 pipeline
FileExportPipeline::FileExportPipeline(const platform::IPathIdentityService& pathIdentityService,
                                       ComputePermitPool* compute) noexcept
    : m_pathIdentityService(&pathIdentityService), m_compute(compute)
{}

// 목적: legacy injected pipeline의 단일 file request를 기본 prepared item으로 변환
// 입력: request: file 또는 batch 요청, cancellationToken: cooperative cancellation 상태
// 출력: 단일 file item 또는 지원되지 않는 batch/cancellation 오류
ExportPreparationResult IExportPipeline::prepare(const ExportRequest& request,
                                                 const types::CancellationToken& cancellationToken) const
{
    if (cancellationToken.isCancellationRequested())
    {
        return ExportPreparationResult::failure(makeCancelledError());
    }
    if (!std::holds_alternative<ExportFileRequest>(request))
    {
        return ExportPreparationResult::failure(makeError(
            types::ErrorCode::InvalidArgument,
            QStringLiteral("The injected export pipeline does not support item preparation for batch requests.")));
    }

    PreparedExport prepared;
    prepared.items.push_back({std::get<ExportFileRequest>(request), {}});
    return ExportPreparationResult::success(std::move(prepared));
}

// 목적: legacy pipeline execute 결과를 단일 item 결과로 호환 변환
// 입력: item: 준비된 단일 file 값, cancellationToken: cooperative cancellation 상태
// 출력: 첫 report item 또는 pipeline-level 오류를 item failure로 변환한 값
ExportItemResult IExportPipeline::executeItem(const PreparedExportItem& item,
                                              const types::CancellationToken& cancellationToken) const
{
    if (item.preparationError.has_value())
    {
        return makeFailedItem(item.request.source.path, item.request.outputPath, *item.preparationError);
    }
    const ExportPipelineResult result =
        execute(ExportRequest{item.request}, cancellationToken, [](const ExportProgressSnapshot&) {});
    if (result.hasError())
    {
        return makeFailedItem(item.request.source.path, item.request.outputPath, result.error());
    }
    if (result.value().items.isEmpty())
    {
        return makeFailedItem(
            item.request.source.path,
            item.request.outputPath,
            makeError(types::ErrorCode::Unknown, QStringLiteral("The export pipeline returned no item result.")));
    }
    return result.value().items.constFirst();
}

// 목적: file 또는 folder request를 resolved immutable item 목록으로 준비
// 입력: request: file 또는 batch 요청, cancellationToken: cooperative cancellation 상태
// 출력: item 목록 또는 scan/output/catalog 준비 오류
ExportPreparationResult FileExportPipeline::prepare(const ExportRequest& request,
                                                    const types::CancellationToken& cancellationToken) const
{
    return std::visit(
        [&](const auto& typedRequest) -> ExportPreparationResult {
            using RequestType = std::decay_t<decltype(typedRequest)>;
            if constexpr (std::is_same_v<RequestType, ExportFileRequest>)
            {
                ExportPreparationResult prepared =
                    prepareFileRequest(typedRequest, m_catalogAccessMutex, cancellationToken);
                if (!prepared.hasError())
                {
                    if (const std::optional<types::CoreError> error =
                            validatePreparedPathSet(prepared.value().items, *m_pathIdentityService);
                        error.has_value())
                    {
                        return ExportPreparationResult::failure(*error);
                    }
                }
                return prepared;
            }
            else if constexpr (std::is_same_v<RequestType, ExportBatchRequest>)
            {
                return prepareBatchRequest(
                    typedRequest, cancellationToken, m_catalogAccessMutex, *m_pathIdentityService);
            }
            else
            {
                return prepareItemListRequest(
                    typedRequest, cancellationToken, m_catalogAccessMutex, *m_pathIdentityService);
            }
        },
        request);
}

// 목적: Local admission용 원본 면적을 background에서 header만 읽어 조회
// 입력: source — 준비된 원본, token — request 취소 상태
// 출력: 원본 pixel 수 또는 미지원·실패·취소 시 빈 값
std::optional<std::uint64_t> FileExportPipeline::readSourcePixels(const types::FileDescriptor& source,
                                                                  const types::CancellationToken& token) const
{
    if (token.isCancellationRequested())
    {
        return std::nullopt;
    }
    std::optional<std::uint64_t> pixels;
    if (source.kind == types::SupportedFileKind::Raw)
    {
        pixels = raw::readRawSourcePixels(QFileInfo(source.path).filesystemFilePath());
    }
    else if (source.kind == types::SupportedFileKind::RasterImage)
    {
        const QSize size = QImageReader(source.path).size();
        if (!size.isEmpty())
        {
            pixels = static_cast<std::uint64_t>(size.width()) * static_cast<std::uint64_t>(size.height());
        }
    }
    return token.isCancellationRequested() ? std::nullopt : pixels;
}

// 목적: 준비된 file item 하나를 RAW/raster processing leaf로 실행
// 입력: item: resolved source/output/develop 값, cancellationToken: cooperative cancellation 상태
// 출력: item 단위 성공 또는 실패 상세 결과
ExportItemResult FileExportPipeline::executeItem(const PreparedExportItem& item,
                                                 const types::CancellationToken& cancellationToken) const
{
    return executePreparedItem(item, cancellationToken, makeDevelopRunner(m_compute, cancellationToken));
}

// 목적: Core domain module을 조합해 file-backed export request 처리
// 입력: request: file 또는 batch 요청, cancellationToken: cooperative cancellation 상태, progress: 진행 callback
// 출력: item별 상세 report 또는 scan, catalog, output 준비 오류
ExportPipelineResult FileExportPipeline::execute(const ExportRequest& request,
                                                 const types::CancellationToken& cancellationToken,
                                                 const ExportProgressCallback& progress) const
{
    const auto compute = makeDevelopRunner(m_compute, cancellationToken);
    return std::visit(
        [&](const auto& typedRequest) -> ExportPipelineResult {
            using RequestType = std::decay_t<decltype(typedRequest)>;
            if constexpr (std::is_same_v<RequestType, ExportFileRequest>)
            {
                return executeFileRequest(
                    typedRequest, cancellationToken, progress, m_catalogAccessMutex, *m_pathIdentityService, compute);
            }
            else if constexpr (std::is_same_v<RequestType, ExportBatchRequest>)
            {
                return executeBatchRequest(
                    typedRequest, cancellationToken, progress, m_catalogAccessMutex, *m_pathIdentityService, compute);
            }
            else
            {
                return executeItemListRequest(
                    typedRequest, cancellationToken, progress, m_catalogAccessMutex, *m_pathIdentityService, compute);
            }
        },
        request);
}

}  // namespace flexraw::core::orchestration
