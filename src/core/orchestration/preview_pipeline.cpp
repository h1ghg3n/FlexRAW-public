#include "preview_pipeline.h"

#include <algorithm>
#include <chrono>
#include <limits>
#include <optional>
#include <utility>
#include <vector>

#include <QDir>
#include <QFileInfo>

#include "compute_permit_pool.h"
#include "develop_geometry_qt_adapter.h"
#include "develop_processing.h"
#include "geometry_processing.h"
#include "local_mask_document.h"
#include "local_mask_geometry.h"
#include "log.h"
#include "preview_cache.h"
#include "preview_geometry_qt_adapter.h"
#include "thumbnail_preview.h"

namespace flexraw::core::orchestration
{
namespace
{

using Clock = std::chrono::steady_clock;
constexpr int InteractivePreviewScaleDivisor = 2;

// 목적: request context의 형태와 source metadata를 read 직전에 검증
// 입력: immutable request
// 출력: 성공 또는 잘못된 context/source 변경 오류
[[nodiscard]] preview::PreviewSourceBindingResult validateRequestSource(const PreviewRequest& request)
{
    if (request.sourceReadContext &&
        (request.sourceReadContext->bindingToken == 0 || request.sourceReadContext->sessionKey.isEmpty() ||
         request.sourceReadContext->sourcePath != request.source.path))
    {
        return preview::PreviewSourceBindingResult::failure(
            {types::ErrorCode::InvalidArgument, QStringLiteral("Preview source read context is invalid.")});
    }
    return preview::validatePreviewSourceBinding(
        request.source.path, request.sourceReadContext ? request.sourceReadContext->binding : std::nullopt);
}

// 목적: steady clock 구간을 millisecond 단위 timing 값으로 변환
// 입력: startedAt: 측정 시작 시각
// 출력: 시작 이후 경과 millisecond
[[nodiscard]] qint64 elapsedMilliseconds(Clock::time_point startedAt)
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - startedAt).count();
}

// 목적: orchestration preview tier를 file cache tier로 변환
// 입력: tier: orchestration contract의 품질 단계
// 출력: PreviewCache가 사용하는 품질 단계
[[nodiscard]] preview::PreviewCacheTier toCacheTier(PreviewTier tier)
{
    return tier == PreviewTier::Thumbnail ? preview::PreviewCacheTier::Thumbnail : preview::PreviewCacheTier::Standard;
}

// 목적: 요청 tier에 맞는 source preview를 file에서 decode
// 입력: request: source와 target 정보를 포함한 요청, tier: decode 품질 단계
// 출력: develop 전 source QImage 또는 구조화된 오류
[[nodiscard]] preview::PreviewSourceImageResult decodeSource(const PreviewRequest& request, PreviewTier tier)
{
    if (tier == PreviewTier::Thumbnail)
    {
        return preview::loadFilePreviewSource(request.source, request.targetSize);
    }

    if (request.source.kind != types::SupportedFileKind::Raw)
    {
        if (request.source.kind == types::SupportedFileKind::RasterImage)
        {
            return preview::loadStandardRasterPreviewSource(request.source, request.targetSize);
        }
        return preview::PreviewSourceImageResult::failure(
            {types::ErrorCode::UnsupportedFormat, QStringLiteral("Standard preview source format is unsupported.")});
    }

    return preview::loadStandardRawPreviewSource(request.source.path, request.targetSize);
}

// 목적: full source geometry에 user rotation과 committed crop을 적용한 logical output 크기 계산
// 입력: sourceSize: source orientation 적용 후 크기, params: current Develop geometry recipe
// 출력: 정확히 계산 가능하면 full source pixel 크기, 아니면 빈 값
[[nodiscard]] std::optional<QSize> resolveSourceOutputSize(const std::optional<QSize>& sourceSize,
                                                           const types::DevelopParams& params)
{
    if (!sourceSize.has_value() || !sourceSize->isValid())
    {
        return std::nullopt;
    }
    const geometry::GeometrySizeResult rotated =
        geometry::resolveRightAngleOutputSize(static_cast<std::uint32_t>(sourceSize->width()),
                                              static_cast<std::uint32_t>(sourceSize->height()),
                                              params.rightAngleRotation);
    if (rotated.hasError())
    {
        return std::nullopt;
    }
    const geometry::GeometryPlanResult plan =
        geometry::resolveGeometryPlan(rotated.value().width, rotated.value().height, params.crop, 0);
    if (plan.hasError())
    {
        return std::nullopt;
    }
    return QSize{static_cast<int>(plan.value().outputRegion.width), static_cast<int>(plan.value().outputRegion.height)};
}

// 목적: source file version과 preview geometry를 표현하는 memory cache key 생성
// 입력: request: source와 target 정보를 포함한 요청, tier: preview 품질 단계
// 출력: 현재 file metadata에 연결된 cache key
[[nodiscard]] QString makeSourceCacheKey(const PreviewRequest& request, PreviewTier tier)
{
    const QFileInfo fileInfo(QDir::cleanPath(request.source.path));
    const QString absolutePath = fileInfo.absoluteFilePath();

    return QStringLiteral("%1\n%2\n%3\n%4\n%5x%6")
               .arg(absolutePath)
               .arg(fileInfo.size())
               .arg(fileInfo.lastModified().toMSecsSinceEpoch())
               .arg(tier == PreviewTier::Thumbnail ? 0 : 1)
               .arg(request.targetSize.width())
               .arg(request.targetSize.height()) +
           (request.sourceReadContext && request.sourceReadContext->binding
                ? QString::fromLatin1(request.sourceReadContext->binding->fingerprint.sha256.toHex())
                : QStringLiteral("unbound"));
}

// 목적: interactive render의 pixel 수를 줄이되 final render는 cached source를 그대로 유지
// 입력: sourceImage: develop 전 source, renderMode: interactive 또는 final 정책
// 출력: develop에 사용할 implicit-shared 또는 축소된 image
[[nodiscard]] QImage prepareDevelopSource(const QImage& sourceImage, PreviewRenderMode renderMode)
{
    if (renderMode == PreviewRenderMode::Final)
    {
        return sourceImage;
    }

    const QSize interactiveSize{
        std::max(1, sourceImage.width() / InteractivePreviewScaleDivisor),
        std::max(1, sourceImage.height() / InteractivePreviewScaleDivisor),
    };
    return sourceImage.scaled(interactiveSize, Qt::IgnoreAspectRatio, Qt::FastTransformation);
}

// 목적: Preview Develop이 실제 사용할 수 있는 bounded compute permit 수 계산
// 입력: imageHeight/params — processing geometry와 활성화된 neighborhood 보정, pool — capacity authority
// 출력: 불필요한 permit을 점유하지 않는 1 이상의 희망 permit 수
[[nodiscard]] int desiredDevelopPermits(int imageHeight,
                                        const types::DevelopParams& params,
                                        const ComputePermitPool& pool)
{
    return std::min(pool.snapshot().capacity, develop::maximumUsefulDevelopCpuPermits(imageHeight, params));
}

// 목적: cooperative cancellation로 중단된 내부 pipeline 결과 생성
// 입력: 없음
// 출력: worker가 terminal failure로 publish하지 않을 Cancelled 오류
[[nodiscard]] PreviewPipelineResult makeCancelledResult()
{
    return PreviewPipelineResult::failure(
        {types::ErrorCode::Cancelled, QStringLiteral("Preview pipeline cancellation requested.")});
}

// 목적: 검증된 source grid에서 exact output의 sampling metadata 조립
// 입력: orientation 적용 grid, user recipe와 canonical output region
// 출력: 실제 geometry를 설명하는 내부 sampling 값 또는 오류
[[nodiscard]] std::optional<PreviewEditableSourceGeometry> samplingGeometry(const preview::PreviewSourceGrid& grid,
                                                                            const types::DevelopParams& params,
                                                                            types::PixelRect region)
{
    const auto full = geometry::resolveRightAngleOutputSize(
        grid.orientedFullGeometry.width, grid.orientedFullGeometry.height, params.rightAngleRotation);
    if (full.hasError())
    {
        return std::nullopt;
    }
    return PreviewEditableSourceGeometry{
        grid.orientedFullGeometry, grid.sourceOrientation, params.rightAngleRotation, full.value(), region};
}

// 목적: native detail의 crop-local region을 공통 full canonical plan에 연결
// 입력: transient full source, recipe와 valid detail region
// 출력: resampling 없는 detail의 sampling metadata 또는 빈 값
[[nodiscard]] std::optional<PreviewEditableSourceGeometry> detailSamplingGeometry(
    const preview::PreviewSourceImage& source, const types::DevelopParams& params, const PreviewDetailRegion& region)
{
    if (!source.sourceGrid)
    {
        return std::nullopt;
    }
    const auto full = geometry::resolveRightAngleOutputSize(source.sourceGrid->orientedFullGeometry.width,
                                                            source.sourceGrid->orientedFullGeometry.height,
                                                            params.rightAngleRotation);
    if (full.hasError())
    {
        return std::nullopt;
    }
    const auto plan = geometry::resolvePreviewProjectionPlan(full.value(), full.value(), params.crop, 0);
    if (plan.hasError())
    {
        return std::nullopt;
    }
    const auto& crop = plan.value().canonicalRegion;
    return samplingGeometry(
        *source.sourceGrid, params, {crop.x + region.x, crop.y + region.y, region.width, region.height});
}

struct DevelopedPreview
{
    QImage image;
    std::optional<QSize> sourceSize;
    std::optional<PreviewEditableSourceGeometry> sampling;
};

using DevelopedPreviewResult = types::Result<DevelopedPreview, types::CoreError>;

using PreviewExposureResult = types::Result<std::vector<develop::LocalExposureAdjustment>, types::CoreError>;

// 목적: full recipe를 decode 전에 검증하고 unsupported Thumbnail/unbound 처리를 거절
// 입력: immutable request와 처리 tier
// 출력: document/binding이 유효하면 성공 또는 typed failure
[[nodiscard]] preview::PreviewSourceBindingResult validateLocalPreviewRequest(const PreviewRequest& request,
                                                                              PreviewTier tier)
{
    if (develop::findLocalMaskDocumentValidationIssue(request.localMasks).has_value())
    {
        return preview::PreviewSourceBindingResult::failure(
            {types::ErrorCode::InvalidArgument, QStringLiteral("Preview local recipe is invalid.")});
    }
    if (request.requireVerifiedRasterSource && request.source.kind != types::SupportedFileKind::RasterImage)
    {
        return preview::PreviewSourceBindingResult::failure(
            {types::ErrorCode::InvalidArgument,
             QStringLiteral("Verified Raster source intent requires a Raster file.")});
    }
    if (request.localMasks.masks.empty() && !request.requireVerifiedRasterSource)
    {
        return preview::PreviewSourceBindingResult::success({});
    }
    if (tier != PreviewTier::Standard)
    {
        return preview::PreviewSourceBindingResult::failure(
            {types::ErrorCode::UnsupportedFormat, QStringLiteral("Verified Preview requires Standard source.")});
    }
    if (!request.sourceReadContext || !request.sourceReadContext->binding ||
        !preview::isValidPreviewSourceBinding(*request.sourceReadContext->binding))
    {
        return preview::PreviewSourceBindingResult::failure(
            {types::ErrorCode::Conflict, QStringLiteral("Verified Preview requires a source binding.")});
    }
    return preview::PreviewSourceBindingResult::success({});
}

// 목적: empty recipe에서도 mandatory Raster source의 실제 binding/grid/image consistency 검증
// 입력: immutable request와 decode/cache admission을 거친 source
// 출력: 성공 또는 binding/provenance 오류
[[nodiscard]] preview::PreviewSourceBindingResult validateVerifiedRasterSource(
    const PreviewRequest& request, const preview::PreviewSourceImage& source)
{
    const auto expected = request.sourceReadContext ? request.sourceReadContext->binding : std::nullopt;
    if (!expected || source.sourceBinding != expected)
    {
        return preview::PreviewSourceBindingResult::failure(
            {types::ErrorCode::Conflict, QStringLiteral("Verified Raster source binding is unavailable.")});
    }
    if (!source.sourceGrid ||
        !preview::isValidPreviewSourceGrid(
            *source.sourceGrid,
            {static_cast<std::uint32_t>(source.image.width()), static_cast<std::uint32_t>(source.image.height())}) ||
        !source.sourceSize || !source.sourceSize->isValid() ||
        *source.sourceSize != QSize(static_cast<int>(source.sourceGrid->orientedFullGeometry.width),
                                    static_cast<int>(source.sourceGrid->orientedFullGeometry.height)))
    {
        return preview::PreviewSourceBindingResult::failure(
            {types::ErrorCode::UnsupportedFormat, QStringLiteral("Verified Raster source grid is unavailable.")});
    }
    return preview::PreviewSourceBindingResult::success({});
}

// 목적: verified source basis와 document를 대조하고 enabled geometry를 canonical 계산값으로 투영
// 입력: prevalidated immutable request와 decode/cache에서 검증한 source
// 출력: synchronous Develop 동안 소유할 ordered adjustments 또는 typed 오류
[[nodiscard]] PreviewExposureResult resolveLocalPreviewExposure(const PreviewRequest& request,
                                                                const preview::PreviewSourceImage& source)
{
    if (request.requireVerifiedRasterSource)
    {
        const auto verified = validateVerifiedRasterSource(request, source);
        if (verified.hasError())
        {
            return PreviewExposureResult::failure(verified.error());
        }
    }
    if (request.localMasks.masks.empty())
    {
        return PreviewExposureResult::success({});
    }
    if (!source.sourceGrid || !preview::isValidPreviewSourceGrid(*source.sourceGrid,
                                                                 {static_cast<std::uint32_t>(source.image.width()),
                                                                  static_cast<std::uint32_t>(source.image.height())}))
    {
        return PreviewExposureResult::failure(
            {types::ErrorCode::UnsupportedFormat, QStringLiteral("Local Preview source grid is unavailable.")});
    }
    const auto& binding = request.sourceReadContext->binding;
    const auto& basis = *request.localMasks.sourceBasis;
    const auto& grid = *source.sourceGrid;
    if (source.sourceBinding != binding || basis.sizeBytes != binding->fingerprint.sizeBytes ||
        !std::equal(basis.sha256->begin(),
                    basis.sha256->end(),
                    reinterpret_cast<const std::uint8_t*>(binding->fingerprint.sha256.constData())) ||
        basis.width != grid.orientedFullGeometry.width || basis.height != grid.orientedFullGeometry.height ||
        basis.orientation != grid.sourceOrientation)
    {
        return PreviewExposureResult::failure(
            {types::ErrorCode::Conflict, QStringLiteral("Local mask source basis differs from decoded source.")});
    }
    std::vector<develop::LocalExposureAdjustment> adjustments;
    adjustments.reserve(request.localMasks.masks.size());
    for (const auto& mask : request.localMasks.masks)
    {
        const auto projected = geometry::projectLocalMaskGeometry(
            mask.geometry, basis.width, basis.height, request.params.rightAngleRotation);
        if (projected.hasError())
        {
            return PreviewExposureResult::failure(
                {types::ErrorCode::InvalidArgument, QStringLiteral("Local mask geometry cannot be projected.")});
        }
        if (mask.enabled)
        {
            adjustments.push_back({projected.value(), mask.exposureEv});
        }
    }
    return PreviewExposureResult::success(std::move(adjustments));
}

// 목적: mode별 proxy와 기존 grant 경계를 유지하며 exact 또는 legacy geometry 현상
// 입력: source/grid, 요청/tier, cancellation과 기존 permit authority
// 출력: 현상 결과와 실제 sampling metadata 또는 기존 오류
[[nodiscard]] DevelopedPreviewResult developPreview(const preview::PreviewSourceImage& source,
                                                    const PreviewRequest& request,
                                                    PreviewTier tier,
                                                    const types::CancellationToken& cancellationToken,
                                                    ComputePermitPool& pool,
                                                    PreviewOperationStats& stats)
{
    const auto exposure = resolveLocalPreviewExposure(request, source);
    if (exposure.hasError())
    {
        return DevelopedPreviewResult::failure(exposure.error());
    }
    const QImage input = prepareDevelopSource(source.image, request.renderMode);
    const auto sourceSize = resolveSourceOutputSize(source.sourceSize, request.params);
    const auto started = Clock::now();
    auto permit = pool.acquireUpTo(
        desiredDevelopPermits(input.height(), request.params, pool), 1, cancellationToken, ComputeWorkload::Preview);
    if (!permit)
    {
        return DevelopedPreviewResult::failure(makeCancelledResult().error());
    }
    std::optional<PreviewEditableSourceGeometry> sampling;
    auto developed = develop::DevelopImageResult::failure(
        {types::ErrorCode::InvalidArgument, QStringLiteral("Preview source grid is invalid.")});
    if (tier == PreviewTier::Standard && source.sourceGrid)
    {
        if (preview::isValidPreviewSourceGrid(
                *source.sourceGrid,
                {static_cast<std::uint32_t>(source.image.width()), static_cast<std::uint32_t>(source.image.height())}))
        {
            auto grid = *source.sourceGrid;
            grid.proxyGeometry = {static_cast<std::uint32_t>(input.width()),
                                  static_cast<std::uint32_t>(input.height())};
            auto result = request.localMasks.masks.empty()
                              ? preview::applyExactPreviewGeometry(input, grid, request.params, permit->permitCount())
                              : preview::applyExactPreviewGeometry(
                                    input, grid, request.params, exposure.value(), permit->permitCount());
            if (result.hasValue())
            {
                sampling = samplingGeometry(grid, request.params, result.value().plan.canonicalRegion);
                developed = develop::DevelopImageResult::success(std::move(result.value().image));
            }
            else
            {
                developed = develop::DevelopImageResult::failure(result.error());
            }
        }
    }
    else
    {
        developed = geometry::qt_adapter::applyDevelopGeometry(input, request.params, permit->permitCount());
    }
    permit.reset();
    stats.developMs = elapsedMilliseconds(started);
    if (cancellationToken.isCancellationRequested())
    {
        return DevelopedPreviewResult::failure(makeCancelledResult().error());
    }
    if (developed.hasError())
    {
        return DevelopedPreviewResult::failure(developed.error());
    }
    return DevelopedPreviewResult::success({std::move(developed.value()), sourceSize, sampling});
}

// 목적: successful Develop 결과에 기존 Final 분석을 적용하고 frame 조립
// 입력: 현상 결과, 기존 통계와 mode/cancellation
// 출력: 현재 raster의 frame 또는 분석/취소 오류
[[nodiscard]] PreviewPipelineResult finishPreview(DevelopedPreview developed,
                                                  PreviewOperationStats stats,
                                                  PreviewRenderMode mode,
                                                  const types::CancellationToken& cancellationToken)
{
    PreviewPipelineFrame frame;
    frame.image = std::move(developed.image);
    frame.sourceSize = developed.sourceSize;
    frame.samplingGeometry = developed.sampling;
    frame.stats = stats;
    if (mode == PreviewRenderMode::Interactive)
    {
        return PreviewPipelineResult::success(std::move(frame));
    }
    const auto started = Clock::now();
    const auto histogram = develop::calculateImageHistogram(frame.image);
    if (cancellationToken.isCancellationRequested())
    {
        return makeCancelledResult();
    }
    if (histogram.hasError())
    {
        return PreviewPipelineResult::failure(histogram.error());
    }
    auto clipping = develop::calculateClippingAnalysis(frame.image);
    frame.stats.analysisMs = elapsedMilliseconds(started);
    if (cancellationToken.isCancellationRequested())
    {
        return makeCancelledResult();
    }
    if (clipping.hasError())
    {
        return PreviewPipelineResult::failure(clipping.error());
    }
    frame.histogram = histogram.value();
    frame.clipping = clipping.value().summary;
    frame.hardClippingMap = std::move(clipping.value().hardClippingMap);
    return PreviewPipelineResult::success(std::move(frame));
}

// 목적: persistent full-resolution cache 없이 bounded source-detail frame을 transient 생성
// 입력: request: current Final identity에 묶인 detail 요청, cancellationToken/pool: 실행 경계
// 출력: exact region 크기의 frame 또는 구조화된 오류
[[nodiscard]] PreviewPipelineResult renderDetail(const PreviewRequest& request,
                                                 const types::CancellationToken& cancellationToken,
                                                 ComputePermitPool& pool)
{
    if (!request.detailRegion.has_value())
    {
        return PreviewPipelineResult::failure(
            {types::ErrorCode::InvalidArgument, QStringLiteral("Preview detail region is missing.")});
    }

    PreviewOperationStats stats;
    const Clock::time_point decodeStartedAt = Clock::now();
    auto decoded = (!request.localMasks.masks.empty() || request.requireVerifiedRasterSource) &&
                           request.source.kind == types::SupportedFileKind::RasterImage
                       ? preview::loadFullRasterPreviewSource(request.source)
                       : preview::loadFullFilePreviewSource(request.source);
    stats.decodeMs = elapsedMilliseconds(decodeStartedAt);
    if (cancellationToken.isCancellationRequested())
    {
        return makeCancelledResult();
    }
    if (decoded.hasError())
    {
        return PreviewPipelineResult::failure(decoded.error());
    }
    const auto binding = request.sourceReadContext ? request.sourceReadContext->binding : std::nullopt;
    const auto afterDecode = preview::validatePreviewSourceBinding(request.source.path, binding);
    if (afterDecode.hasError())
    {
        return PreviewPipelineResult::failure(afterDecode.error());
    }
    decoded.value().sourceBinding = binding;
    const auto exposure = resolveLocalPreviewExposure(request, decoded.value());
    if (exposure.hasError())
    {
        return PreviewPipelineResult::failure(exposure.error());
    }

    const Clock::time_point developStartedAt = Clock::now();
    const std::uint32_t halo = develop::requiredDevelopInputHalo(request.params);
    const std::uint32_t requestedHeight = request.detailRegion->height;
    const std::uint32_t boundedHeight = requestedHeight > std::numeric_limits<std::uint32_t>::max() - 2U * halo
                                            ? std::numeric_limits<std::uint32_t>::max()
                                            : requestedHeight + 2U * halo;
    const int desiredPermits =
        desiredDevelopPermits(static_cast<int>(std::min<std::uint32_t>(boundedHeight, std::numeric_limits<int>::max())),
                              request.params,
                              pool);
    std::optional<ComputePermitLease> computePermit =
        pool.acquireUpTo(desiredPermits, 1, cancellationToken, ComputeWorkload::Preview);
    if (!computePermit.has_value())
    {
        return makeCancelledResult();
    }

    const geometry::PixelRect region{
        request.detailRegion->x, request.detailRegion->y, request.detailRegion->width, request.detailRegion->height};
    const auto developed =
        request.localMasks.masks.empty()
            ? geometry::qt_adapter::applyDevelopGeometryRegion(
                  decoded.value().image, request.params, region, computePermit->permitCount())
            : geometry::qt_adapter::applyDevelopGeometryRegion(
                  decoded.value().image, request.params, region, exposure.value(), computePermit->permitCount());
    computePermit.reset();
    stats.developMs = elapsedMilliseconds(developStartedAt);
    if (cancellationToken.isCancellationRequested())
    {
        return makeCancelledResult();
    }
    if (developed.hasError())
    {
        return PreviewPipelineResult::failure(developed.error());
    }

    PreviewPipelineFrame frame;
    frame.image = developed.value();
    frame.stats = stats;
    frame.sourceSize = resolveSourceOutputSize(decoded.value().sourceSize, request.params);
    frame.samplingGeometry = detailSamplingGeometry(decoded.value(), request.params, *request.detailRegion);
    frame.sourceBinding = binding;
    return PreviewPipelineResult::success(std::move(frame));
}

}  // namespace

class FilePreviewPipeline::Impl
{
public:
    struct CachedSource
    {
        QString key;
        QImage image;
        std::optional<QSize> sourceSize;
        std::optional<preview::PreviewSourceGrid> sourceGrid;
        std::optional<types::SourceReadBinding> sourceBinding;
    };

    // 목적: file cache와 worker-local source cache 초기화
    // 입력: cacheRoot: preview cache root directory, computePermitPool: Develop 계산 capacity authority
    // 출력: 초기화된 implementation 객체
    Impl(QString cacheRoot, ComputePermitPool& computePermitPool)
        : cache(std::move(cacheRoot)), computePermitPool(computePermitPool)
    {}

    // 목적: tier별 마지막 source가 현재 cache key와 일치하면 반환
    // 입력: tier: preview 품질 단계, key: 현재 source version key
    // 출력: cache hit이면 implicit-shared QImage, 아니면 빈 값
    [[nodiscard]] std::optional<preview::PreviewSourceImage> findSource(PreviewTier tier, const QString& key) const
    {
        const std::optional<CachedSource>& cached = tier == PreviewTier::Thumbnail ? thumbnailSource : standardSource;

        if (!cached.has_value() || cached->key != key)
        {
            return std::nullopt;
        }

        return preview::PreviewSourceImage{
            cached->image, cached->sourceSize, cached->sourceGrid, cached->sourceBinding};
    }

    // 목적: tier별 마지막 source image를 bounded worker-local cache에 보관
    // 입력: tier: preview 품질 단계, key: source version key, image: develop 전 source image
    // 출력: 없음
    void rememberSource(PreviewTier tier,
                        QString key,
                        QImage image,
                        std::optional<QSize> sourceSize,
                        std::optional<preview::PreviewSourceGrid> sourceGrid,
                        std::optional<types::SourceReadBinding> sourceBinding)
    {
        std::optional<CachedSource>& cached = tier == PreviewTier::Thumbnail ? thumbnailSource : standardSource;
        cached = CachedSource{std::move(key), std::move(image), sourceSize, sourceGrid, std::move(sourceBinding)};
    }

    // 목적: 기존 memory/disk/decode 순서와 cancellation 시 source 보존을 한 곳에서 수행
    // 입력: request/tier와 token, 갱신할 pipeline 통계
    // 출력: implicit-shared source와 grid 또는 cache/decode/cancellation 오류
    preview::PreviewSourceImageResult resolveSource(const PreviewRequest& request,
                                                    PreviewTier tier,
                                                    const types::CancellationToken& token,
                                                    PreviewOperationStats& stats)
    {
        const auto expectedBinding = request.sourceReadContext ? request.sourceReadContext->binding : std::nullopt;
        const auto beforeRead = preview::validatePreviewSourceBinding(request.source.path, expectedBinding);
        if (beforeRead.hasError())
        {
            return preview::PreviewSourceImageResult::failure(beforeRead.error());
        }
        const auto started = Clock::now();
        const auto key = makeSourceCacheKey(request, tier);
        auto source = findSource(tier, key);
        if (source)
        {
            stats.sourceCacheHit = true;
        }
        else
        {
            const auto cached = cache.load(request.source.path, toCacheTier(tier), request.targetSize, expectedBinding);
            if (cached.hasValue() && cached.value().hit)
            {
                source = preview::PreviewSourceImage{cached.value().image,
                                                     cached.value().sourceSize,
                                                     cached.value().sourceGrid,
                                                     cached.value().sourceBinding};
                stats.sourceCacheHit = true;
                rememberSource(tier, key, source->image, source->sourceSize, source->sourceGrid, source->sourceBinding);
            }
            else if (cached.hasError())
            {
                LOG_WARN("preview", "Preview cache read failed: {}", cached.error().message.toStdString());
            }
        }
        stats.cacheReadMs = elapsedMilliseconds(started);
        if (token.isCancellationRequested())
        {
            return preview::PreviewSourceImageResult::failure(makeCancelledResult().error());
        }
        if (source)
        {
            const auto afterRead = preview::validatePreviewSourceBinding(request.source.path, expectedBinding);
            if (afterRead.hasError())
            {
                return preview::PreviewSourceImageResult::failure(afterRead.error());
            }
            if (expectedBinding && source->sourceBinding != expectedBinding)
            {
                return preview::PreviewSourceImageResult::failure(
                    {types::ErrorCode::Conflict,
                     QStringLiteral("Preview cached source binding differs from request.")});
            }
            return preview::PreviewSourceImageResult::success(std::move(*source));
        }
        const auto decodeStarted = Clock::now();
        const auto decoded = decodeSource(request, tier);
        stats.decodeMs = elapsedMilliseconds(decodeStarted);
        if (decoded.hasError())
        {
            return preview::PreviewSourceImageResult::failure(
                token.isCancellationRequested() ? makeCancelledResult().error() : decoded.error());
        }
        source = decoded.value();
        const auto afterDecode = preview::validatePreviewSourceBinding(request.source.path, expectedBinding);
        if (afterDecode.hasError())
        {
            return preview::PreviewSourceImageResult::failure(afterDecode.error());
        }
        source->sourceBinding = expectedBinding;
        rememberSource(tier, key, source->image, source->sourceSize, source->sourceGrid, source->sourceBinding);
        if (token.isCancellationRequested())
        {
            return preview::PreviewSourceImageResult::failure(makeCancelledResult().error());
        }
        const auto writeStarted = Clock::now();
        const auto stored = cache.store(request.source.path,
                                        toCacheTier(tier),
                                        request.targetSize,
                                        source->image,
                                        source->sourceSize,
                                        source->sourceGrid,
                                        source->sourceBinding);
        stats.cacheWriteMs = elapsedMilliseconds(writeStarted);
        if (token.isCancellationRequested())
        {
            return preview::PreviewSourceImageResult::failure(makeCancelledResult().error());
        }
        if (stored.hasError())
        {
            if (stored.error().code == types::ErrorCode::Conflict)
            {
                return preview::PreviewSourceImageResult::failure(stored.error());
            }
            LOG_WARN("preview", "Preview cache write failed: {}", stored.error().message.toStdString());
        }
        return preview::PreviewSourceImageResult::success(std::move(*source));
    }

    preview::PreviewCache cache;
    ComputePermitPool& computePermitPool;
    std::optional<CachedSource> thumbnailSource;
    std::optional<CachedSource> standardSource;
};

// 목적: file-backed preview cache를 사용하는 production pipeline 초기화
// 입력: cacheRoot: preview cache root directory, computePermitPool: Develop 계산 capacity authority
// 출력: 초기화된 pipeline 객체
FilePreviewPipeline::FilePreviewPipeline(QString cacheRoot, ComputePermitPool& computePermitPool)
    : m_impl(std::make_unique<Impl>(std::move(cacheRoot), computePermitPool))
{}

// 목적: pipeline implementation resource 정리
// 입력: 없음
// 출력: 없음
FilePreviewPipeline::~FilePreviewPipeline() = default;

// 목적: cache와 file decoder를 통해 요청 tier를 현상하고 분석
// 입력: request: immutable preview 요청, tier: 생성할 preview 품질 단계, cancellationToken: 중단 상태
// 출력: 완성된 frame 또는 구조화된 오류
PreviewPipelineResult FilePreviewPipeline::render(const PreviewRequest& request,
                                                  PreviewTier tier,
                                                  const types::CancellationToken& cancellationToken)
{
    const auto admitted = validateLocalPreviewRequest(request, tier);
    if (admitted.hasError())
    {
        return PreviewPipelineResult::failure(admitted.error());
    }
    if (cancellationToken.isCancellationRequested())
    {
        return makeCancelledResult();
    }
    const auto beforeRead = validateRequestSource(request);
    if (beforeRead.hasError())
    {
        return PreviewPipelineResult::failure(beforeRead.error());
    }
    if (request.detailRegion.has_value())
    {
        return renderDetail(request, cancellationToken, m_impl->computePermitPool);
    }
    PreviewOperationStats stats;
    auto source = m_impl->resolveSource(request, tier, cancellationToken, stats);
    if (source.hasError())
    {
        return PreviewPipelineResult::failure(source.error());
    }
    auto developed = developPreview(source.value(), request, tier, cancellationToken, m_impl->computePermitPool, stats);
    if (developed.hasError())
    {
        return PreviewPipelineResult::failure(developed.error());
    }
    auto result = finishPreview(std::move(developed.value()), stats, request.renderMode, cancellationToken);
    if (result.hasValue())
    {
        result.value().sourceBinding = source.value().sourceBinding;
    }
    return result;
}

}  // namespace flexraw::core::orchestration
