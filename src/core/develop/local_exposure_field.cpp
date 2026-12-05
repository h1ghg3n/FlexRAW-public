#include <algorithm>
#include <cmath>
#include <limits>
#include <type_traits>
#include <utility>

#include "local_exposure_field_detail.h"

namespace flexraw::core::develop::detail
{
namespace
{

// 목적: 선형 mask의 pixel metric 계수를 한 번 계산
// 입력: 검증할 geometry와 full geometry
// 출력: prepared 계수 또는 표현 불가 geometry 오류
types::Result<PreparedLinearCoverage, LocalMaskProcessingError> prepareLinear(const types::LinearGradientMask& mask,
                                                                              types::PixelSize size)
{
    using Result = types::Result<PreparedLinearCoverage, LocalMaskProcessingError>;
    const double startX = mask.start.x * size.width;
    const double startY = mask.start.y * size.height;
    const double endX = mask.end.x * size.width;
    const double endY = mask.end.y * size.height;
    const double dx = endX - startX;
    const double dy = endY - startY;
    const double length = std::hypot(dx, dy);
    if (!std::isfinite(startX) || !std::isfinite(startY) || !std::isfinite(endX) || !std::isfinite(endY) ||
        !std::isfinite(length) || length <= 0.0)
    {
        return Result::failure({LocalMaskProcessingErrorCode::InvalidMaskGeometry});
    }
    return Result::success({startX, startY, length, dx / length, dy / length, mask.inverted});
}

// 목적: 방사형 mask의 source metric과 회전 계수를 한 번 계산
// 입력: 검증할 geometry와 full geometry
// 출력: prepared 계수 또는 표현 불가 geometry 오류
types::Result<PreparedRadialCoverage, LocalMaskProcessingError> prepareRadial(const types::RadialGradientMask& mask,
                                                                              types::PixelSize size)
{
    using Result = types::Result<PreparedRadialCoverage, LocalMaskProcessingError>;
    const double centerX = mask.center.x * size.width;
    const double centerY = mask.center.y * size.height;
    const double radiusX = mask.radiusX * size.width;
    const double radiusY = mask.radiusY * size.height;
    if (!std::isfinite(centerX) || !std::isfinite(centerY) || !std::isfinite(radiusX) || !std::isfinite(radiusY))
    {
        return Result::failure({LocalMaskProcessingErrorCode::InvalidMaskGeometry});
    }
    // 반경의 역수를 저장하면 subnormal radius의 0/radius를 0*inf로 바꿀 수 있어 division을 유지합니다.
    return Result::success({centerX,
                            centerY,
                            radiusX,
                            radiusY,
                            std::cos(mask.rotationRadians),
                            std::sin(mask.rotationRadians),
                            mask.feather,
                            mask.inverted});
}

// 목적: LM-1 식과 같은 연산 순서로 준비된 shape coverage 계산
// 입력: prepared shape와 canonical absolute pixel center
// 출력: finite [0,1] coverage 또는 non-finite sentinel
double preparedCoverage(const PreparedLocalExposureAdjustment& adjustment, double x, double y) noexcept
{
    return std::visit(
        [&](const auto& shape) {
            using Shape = std::decay_t<decltype(shape)>;
            double coverage;
            if constexpr (std::is_same_v<Shape, PreparedLinearCoverage>)
            {
                coverage = ((x - shape.startX) / shape.length) * shape.unitX +
                           ((y - shape.startY) / shape.length) * shape.unitY;
            }
            else
            {
                const double dx = x - shape.centerX;
                const double dy = y - shape.centerY;
                const double ellipseX = (shape.cosine * dx + shape.sine * dy) / shape.radiusX;
                const double ellipseY = (-shape.sine * dx + shape.cosine * dy) / shape.radiusY;
                const double radius = std::hypot(ellipseX, ellipseY);
                if (!std::isfinite(radius))
                {
                    return std::numeric_limits<double>::quiet_NaN();
                }
                coverage = radius <= 1.0 ? 1.0 : 0.0;
                if (shape.feather > 0.0)
                {
                    const double transition = std::clamp((1.0 - radius) / shape.feather, 0.0, 1.0);
                    coverage = transition * transition * (3.0 - 2.0 * transition);
                }
            }
            if (!std::isfinite(coverage))
            {
                return std::numeric_limits<double>::quiet_NaN();
            }
            const double bounded = std::clamp(coverage, 0.0, 1.0);
            return shape.inverted ? 1.0 - bounded : bounded;
        },
        adjustment.geometry);
}

// 목적: output grid의 위상을 halo까지 연장한 canonical sample center 계산
// 입력: 검증된 grid와 input-local index
// 출력: unsigned 차감 없이 계산한 absolute sample 좌표
std::pair<double, double> gridSample(const LocalExposureSamplingGrid& grid,
                                     std::uint32_t column,
                                     std::uint32_t row) noexcept
{
    const auto& region = grid.canonicalRegion;
    const auto& output = grid.outputSize;
    const auto& offset = grid.outputInInput;
    return {
        static_cast<double>(region.x) + (static_cast<double>(column) - offset.x + 0.5) * region.width / output.width,
        static_cast<double>(region.y) + (static_cast<double>(row) - offset.y + 0.5) * region.height / output.height};
}

// 목적: scaled grid의 구조와 실제 input 전체 sample이 canonical source 안에 있는지 검증
// 입력: borrowed field와 actual input 크기
// 출력: native/축소 grid와 halo가 모두 유효하면 true
bool isValidGrid(const LocalExposureGridFieldView& field, std::uint32_t width, std::uint32_t height)
{
    const auto full = field.canonicalFullGeometry;
    const auto& grid = field.grid;
    const auto& region = grid.canonicalRegion;
    const auto& output = grid.outputSize;
    const auto& offset = grid.outputInInput;
    if (full.width == 0 || full.height == 0 || width == 0 || height == 0 || region.width == 0 || region.height == 0 ||
        output.width == 0 || output.height == 0 || output.width > region.width || output.height > region.height ||
        region.x > full.width || region.y > full.height || region.width > full.width - region.x ||
        region.height > full.height - region.y || offset.width != output.width || offset.height != output.height ||
        offset.x > width || offset.y > height || offset.width > width - offset.x || offset.height > height - offset.y)
    {
        return false;
    }
    const auto inside = [full](const auto& sample) {
        return std::isfinite(sample.first) && std::isfinite(sample.second) && sample.first >= 0.0 &&
               sample.second >= 0.0 && sample.first <= full.width && sample.second <= full.height;
    };
    return inside(gridSample(grid, 0, 0)) && inside(gridSample(grid, width - 1, height - 1));
}

// 목적: native/grid가 같은 geometry·EV 검증과 mask별 계수 준비 authority 사용
// 입력: borrowed adjustment, full/input geometry와 검증된 sampling 값
// 출력: effective mask 수에 비례하는 scratch 또는 기존 typed 오류
LocalExposurePreparationResult prepareExposureAdjustments(
    std::span<const LocalExposureAdjustment> adjustments,
    types::PixelSize size,
    types::PixelSize inputSize,
    std::variant<types::PixelRect, LocalExposureSamplingGrid> sampling)
{
    PreparedLocalExposureField prepared{inputSize, std::move(sampling), {}};
    const auto effectiveCount =
        std::count_if(adjustments.begin(), adjustments.end(), [](const auto& item) { return item.exposureEv != 0.0F; });
    prepared.adjustments.reserve(static_cast<std::size_t>(effectiveCount));
    for (const auto& item : adjustments)
    {
        if (!types::isValidLocalMaskGeometry(item.geometry))
        {
            return LocalExposurePreparationResult::failure({LocalMaskProcessingErrorCode::InvalidMaskGeometry});
        }
        if (!std::isfinite(item.exposureEv))
        {
            return LocalExposurePreparationResult::failure({LocalMaskProcessingErrorCode::InvalidExposureParameters});
        }
        if (const auto* linear = std::get_if<types::LinearGradientMask>(&item.geometry))
        {
            auto shape = prepareLinear(*linear, size);
            if (shape.hasError())
            {
                return LocalExposurePreparationResult::failure(shape.error());
            }
            if (item.exposureEv != 0.0F)
            {
                prepared.adjustments.push_back({shape.value(), item.exposureEv});
            }
        }
        else
        {
            auto shape = prepareRadial(std::get<types::RadialGradientMask>(item.geometry), size);
            if (shape.hasError())
            {
                return LocalExposurePreparationResult::failure(shape.error());
            }
            if (item.exposureEv != 0.0F)
            {
                prepared.adjustments.push_back({shape.value(), item.exposureEv});
            }
        }
    }
    return LocalExposurePreparationResult::success(std::move(prepared));
}

// 목적: 기존 native 연산 순서 또는 새 scaled grid 식으로 sample 선택
// 입력: prepared field와 bounds 검사된 input index
// 출력: absolute canonical pixel center
std::pair<double, double> exposureSample(const PreparedLocalExposureField& field,
                                         std::uint32_t column,
                                         std::uint32_t row) noexcept
{
    if (const auto* region = std::get_if<types::PixelRect>(&field.sampling))
    {
        return {static_cast<double>(region->x) + column + 0.5, static_cast<double>(region->y) + row + 0.5};
    }
    return gridSample(std::get<LocalExposureSamplingGrid>(field.sampling), column, row);
}

}  // namespace

// 목적: 1:1 region 검증 뒤 공통 adjustment 준비
// 입력: borrowed native field와 실제 raster 크기
// 출력: 기존 native sample 연산 순서를 유지한 scratch 또는 오류
LocalExposurePreparationResult prepareLocalExposureField(const LocalExposureFieldView& field,
                                                         std::uint32_t width,
                                                         std::uint32_t height)
{
    const auto size = field.canonicalFullGeometry;
    const auto region = field.region;
    if (size.width == 0 || size.height == 0 || width == 0 || height == 0 || region.width != width ||
        region.height != height || region.x > size.width || region.y > size.height ||
        region.width > size.width - region.x || region.height > size.height - region.y)
    {
        return LocalExposurePreparationResult::failure({LocalMaskProcessingErrorCode::InvalidSourceGeometry});
    }
    return prepareExposureAdjustments(field.adjustments, size, {width, height}, region);
}

// 목적: scaled/halo grid 검증 뒤 공통 adjustment 준비
// 입력: borrowed grid field와 실제 input 크기
// 출력: 검증된 grid 또는 byte-equivalent native sampling의 scratch
LocalExposurePreparationResult prepareLocalExposureGridField(const LocalExposureGridFieldView& field,
                                                             std::uint32_t width,
                                                             std::uint32_t height)
{
    if (!isValidGrid(field, width, height))
    {
        return LocalExposurePreparationResult::failure({LocalMaskProcessingErrorCode::InvalidSourceGeometry});
    }
    const auto& grid = field.grid;
    const auto& region = grid.canonicalRegion;
    const auto& offset = grid.outputInInput;
    std::variant<types::PixelRect, LocalExposureSamplingGrid> sampling{grid};
    if (region.width == grid.outputSize.width && region.height == grid.outputSize.height && region.x >= offset.x &&
        region.y >= offset.y)
    {
        sampling = types::PixelRect{region.x - offset.x, region.y - offset.y, width, height};
    }
    return prepareExposureAdjustments(
        field.adjustments, field.canonicalFullGeometry, {width, height}, std::move(sampling));
}

// 목적: 저장 순서의 weighted EV를 절대 pixel center에서 합산해 RGB gain 계산
// 입력: prepared field와 input-local column/row
// 출력: finite exp2 gain 또는 수치 오류
LocalExposureGainResult calculateLocalExposureGain(const PreparedLocalExposureField& field,
                                                   std::uint32_t column,
                                                   std::uint32_t row) noexcept
{
    if (column >= field.inputSize.width || row >= field.inputSize.height)
    {
        return LocalExposureGainResult::failure({LocalMaskProcessingErrorCode::InvalidSamplePoint});
    }
    const auto [x, y] = exposureSample(field, column, row);
    double weightedEv = 0.0;
    for (const auto& item : field.adjustments)
    {
        const double coverage = preparedCoverage(item, x, y);
        if (!std::isfinite(coverage))
        {
            return LocalExposureGainResult::failure({LocalMaskProcessingErrorCode::NonFiniteResult});
        }
        weightedEv += item.exposureEv * coverage;
    }
    const double gain = std::exp2(weightedEv);
    if (!std::isfinite(gain))
    {
        return LocalExposureGainResult::failure({LocalMaskProcessingErrorCode::NonFiniteResult});
    }
    return LocalExposureGainResult::success(gain);
}

}  // namespace flexraw::core::develop::detail
