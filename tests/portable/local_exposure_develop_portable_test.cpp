#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <vector>

#include <gtest/gtest.h>

#include "develop_processing.h"
#include "develop_regression_fixture.h"
#include "local_exposure_field_detail.h"
#include "local_mask_processing.h"

namespace flexraw::core::develop
{
namespace
{

class DevelopTestPixels
{
public:
    // 목적: padding과 alpha가 있는 deterministic caller-owned test storage 생성
    // 입력: logical width/height
    // 출력: source와 destination이 분리된 test pixels
    explicit DevelopTestPixels(std::uint32_t width = 67, std::uint32_t height = 131)
        : width(width),
          height(height),
          sourceStride(width * 4 + 7),
          destinationStride(width * 4 + 13),
          source(sourceStride * height, 0xA3),
          destination(destinationStride * height, 0xCD)
    {
        test::fillDevelopSource(source, width, height, sourceStride);
    }

    // 목적: public masked entry를 caller-owned view로 호출
    // 입력: field, global params와 grant
    // 출력: 실제 processing 결과
    DevelopProcessingResult masked(const LocalExposureFieldView& field,
                                   const types::DevelopParams& params = {},
                                   int permits = 1)
    {
        return applyDevelop(*image::ConstRgba8ImageView::create(width, height, sourceStride, source),
                            *image::MutableRgba8ImageView::create(width, height, destinationStride, destination),
                            params,
                            field,
                            permits);
    }

    // 목적: scaled/halo public entry를 동일 caller-owned storage로 호출
    // 입력: sampled field, global params와 grant
    // 출력: 실제 processing 결과
    DevelopProcessingResult sampled(const LocalExposureGridFieldView& field,
                                    const types::DevelopParams& params = {},
                                    int permits = 1)
    {
        return applyDevelop(*image::ConstRgba8ImageView::create(width, height, sourceStride, source),
                            *image::MutableRgba8ImageView::create(width, height, destinationStride, destination),
                            params,
                            field,
                            permits);
    }

    // 목적: 기존 public global entry로 동일 storage 처리
    // 입력: params와 grant
    // 출력: 실제 processing 결과
    DevelopProcessingResult global(const types::DevelopParams& params = {}, int permits = 1)
    {
        return applyDevelop(*image::ConstRgba8ImageView::create(width, height, sourceStride, source),
                            *image::MutableRgba8ImageView::create(width, height, destinationStride, destination),
                            params,
                            permits);
    }

    // 목적: 동일 크기 source에 이전 stage의 logical output 복사
    // 입력: 다른 test storage의 destination
    // 출력: padding을 보존한 다음 stage input
    void useOutputAsSource(const DevelopTestPixels& previous)
    {
        for (std::uint32_t row = 0; row < height; ++row)
        {
            std::copy_n(previous.destination.data() + row * previous.destinationStride,
                        width * 4,
                        source.data() + row * sourceStride);
        }
    }

    // 목적: logical output만 비교용 tight bytes로 투영
    // 입력: 없음
    // 출력: row padding을 제외한 RGBA bytes
    std::vector<std::uint8_t> logical() const
    {
        std::vector<std::uint8_t> result;
        for (std::uint32_t row = 0; row < height; ++row)
        {
            const auto first = destination.begin() + row * destinationStride;
            result.insert(result.end(), first, first + width * 4);
        }
        return result;
    }

    // 목적: source alpha와 destination padding 보존 확인
    // 입력: 없음
    // 출력: GTest assertion
    void expectAlphaAndPadding() const
    {
        for (std::uint32_t row = 0; row < height; ++row)
        {
            for (std::uint32_t column = 0; column < width; ++column)
            {
                EXPECT_EQ(destination[row * destinationStride + column * 4 + 3],
                          source[row * sourceStride + column * 4 + 3]);
            }
            EXPECT_TRUE(std::all_of(destination.begin() + row * destinationStride + width * 4,
                                    destination.begin() + (row + 1) * destinationStride,
                                    [](auto value) { return value == 0xCD; }));
        }
    }

    std::uint32_t width;
    std::uint32_t height;
    std::size_t sourceStride;
    std::size_t destinationStride;
    std::vector<std::uint8_t> source;
    std::vector<std::uint8_t> destination;
};

// 목적: 모든 pixel에 coverage 1인 analytic shape 생성
// 입력: EV
// 출력: finite constant-coverage adjustment
LocalExposureAdjustment fullCoverage(float ev)
{
    return {types::LinearGradientMask{{-1.0, 0.5}, {0.0, 0.5}, false}, ev};
}

// 목적: 여러 analytic shape를 포함한 overlapping field 생성
// 입력: 없음
// 출력: stored order가 고정된 reference workload
std::vector<LocalExposureAdjustment> mixedField()
{
    return {{types::LinearGradientMask{{-0.2, 0.1}, {1.2, 0.9}, false}, 0.8F},
            {types::RadialGradientMask{{0.4, 0.55}, 0.27, 0.35, 0.7, 0.6, false}, -0.5F},
            {types::RadialGradientMask{{1.1, -0.1}, 0.4, 0.3, -0.4, 0.0, true}, 0.2F}};
}

// 목적: LM-1 public coverage로 독립 weighted exposure oracle 계산
// 입력: adjustment 목록과 absolute pixel center
// 출력: 합산 뒤 한 번 계산한 reference gain
double referenceGain(std::span<const LocalExposureAdjustment> adjustments, const LocalMaskSourceSample& sample)
{
    double ev = 0.0;
    for (const auto& item : adjustments)
    {
        const auto coverage =
            std::visit([&](const auto& shape) { return calculateLocalMaskCoverage(shape, sample); }, item.geometry);
        EXPECT_TRUE(coverage.hasValue());
        if (coverage.hasError())
        {
            return std::numeric_limits<double>::quiet_NaN();
        }
        ev += item.exposureEv * coverage.value();
    }
    return std::exp2(ev);
}

TEST(LocalExposureDevelopTest, EmptyAndZeroFieldsPreserveGlobalMatrixAndOwnership)
{
    const std::array<LocalExposureAdjustment, 1> zero{fullCoverage(0.0F)};
    for (const auto& item : test::globalDevelopCases())
    {
        for (const int permits : {1, 4})
        {
            SCOPED_TRACE(item.name);
            DevelopTestPixels reference;
            ASSERT_TRUE(reference.global(item.params, permits).hasValue());
            for (const auto adjustments :
                 {std::span<const LocalExposureAdjustment>{}, std::span<const LocalExposureAdjustment>{zero}})
            {
                DevelopTestPixels actual;
                const auto input = actual.source;
                ASSERT_TRUE(actual.masked({adjustments, {67, 131}, {0, 0, 67, 131}}, item.params, permits).hasValue());
                EXPECT_EQ(actual.logical(), reference.logical());
                EXPECT_EQ(actual.source, input);
                actual.expectAlphaAndPadding();
            }
        }
    }
}

TEST(LocalExposureDevelopTest, AppliesAfterContrastBeforeQuantization)
{
    DevelopTestPixels pixels(1, 1);
    std::fill_n(pixels.source.begin(), 3, 128);
    const std::array adjustments{fullCoverage(1.0F)};
    types::DevelopParams params;
    params.contrast = 0.4F;
    ASSERT_TRUE(pixels.masked({adjustments, {1, 1}, {0, 0, 1, 1}}, params).hasValue());
    EXPECT_EQ(pixels.destination[0], 181);
    EXPECT_EQ(pixels.destination[1], 181);
    EXPECT_EQ(pixels.destination[2], 181);
    pixels.expectAlphaAndPadding();
}

TEST(LocalExposureDevelopTest, KeepsHslAfterLocalProjection)
{
    const auto adjustments = mixedField();
    types::DevelopParams params = test::globalDevelopCases()[1].params;
    DevelopTestPixels local;
    ASSERT_TRUE(local.masked({adjustments, {67, 131}, {0, 0, 67, 131}}, params).hasValue());
    types::DevelopParams hsl;
    hsl.hsl = test::globalDevelopCases()[2].params.hsl;
    DevelopTestPixels expected;
    expected.useOutputAsSource(local);
    ASSERT_TRUE(expected.global(hsl).hasValue());
    DevelopTestPixels actual;
    params.hsl = hsl.hsl;
    ASSERT_TRUE(actual.masked({adjustments, {67, 131}, {0, 0, 67, 131}}, params).hasValue());
    EXPECT_EQ(actual.logical(), expected.logical());
}

TEST(LocalExposureDevelopTest, KeepsFullNeighborhoodChainAfterMaskedPointLocalAndPermitEquivalent)
{
    const auto adjustments = mixedField();
    const auto combined = test::globalDevelopCases()[6].params;
    auto point = combined;
    point.luminanceNoiseReduction = 0.0F;
    point.colorNoiseReduction = 0.0F;
    point.clarity = 0.0F;
    point.sharpeningAmount = 0.0F;
    DevelopTestPixels pointResult;
    ASSERT_TRUE(pointResult.masked({adjustments, {67, 131}, {0, 0, 67, 131}}, point).hasValue());
    types::DevelopParams spatial;
    spatial.luminanceNoiseReduction = combined.luminanceNoiseReduction;
    spatial.colorNoiseReduction = combined.colorNoiseReduction;
    spatial.clarity = combined.clarity;
    spatial.sharpeningAmount = combined.sharpeningAmount;
    spatial.sharpeningRadius = combined.sharpeningRadius;
    spatial.sharpeningDetail = combined.sharpeningDetail;
    spatial.sharpeningMasking = combined.sharpeningMasking;
    DevelopTestPixels expected;
    expected.useOutputAsSource(pointResult);
    ASSERT_TRUE(expected.global(spatial).hasValue());
    for (const int permits : {1, 4})
    {
        DevelopTestPixels actual;
        ASSERT_TRUE(actual.masked({adjustments, {67, 131}, {0, 0, 67, 131}}, combined, permits).hasValue());
        EXPECT_EQ(actual.logical(), expected.logical());
        actual.expectAlphaAndPadding();
    }
}

TEST(LocalExposureDevelopTest, PreparedGainMatchesLm1ReferenceAcrossAbsoluteRegions)
{
    auto adjustments = mixedField();
    adjustments.push_back({types::LinearGradientMask{{0.7, -0.2}, {0.1, 1.2}, true}, -0.7F});
    adjustments.push_back({types::RadialGradientMask{{0.5, 0.5}, 0.3, 0.2, 1e100, 1.0, false}, 0.35F});
    const auto prepared = detail::prepareLocalExposureField({adjustments, {1001, 751}, {117, 239, 43, 67}}, 43, 67);
    ASSERT_TRUE(prepared.hasValue());
    for (std::uint32_t row = 0; row < 67; ++row)
    {
        for (std::uint32_t column = 0; column < 43; ++column)
        {
            const auto actual = detail::calculateLocalExposureGain(prepared.value(), column, row);
            ASSERT_TRUE(actual.hasValue());
            EXPECT_NEAR(actual.value(), referenceGain(adjustments, {1001, 751, 117.5 + column, 239.5 + row}), 1e-12);
        }
    }
}

TEST(LocalExposureDevelopTest, FullFrameAndHaloExpandedRegionProduceIdenticalCore)
{
    constexpr std::uint32_t Width = 73;
    constexpr std::uint32_t Height = 137;
    const types::PixelRect core{13, 52, 29, 57};
    const auto adjustments = mixedField();
    const auto params = test::globalDevelopCases()[6].params;
    const auto halo = requiredDevelopInputHalo(params);
    ASSERT_LE(halo, core.x);
    ASSERT_LE(halo, core.y);
    ASSERT_LE(core.x + core.width + halo, Width);
    ASSERT_LE(core.y + core.height + halo, Height);
    const types::PixelRect input{core.x - halo, core.y - halo, core.width + 2 * halo, core.height + 2 * halo};
    DevelopTestPixels full(Width, Height);
    ASSERT_TRUE(full.masked({adjustments, {Width, Height}, {0, 0, Width, Height}}, params, 4).hasValue());
    DevelopTestPixels region(input.width, input.height);
    for (std::uint32_t row = 0; row < input.height; ++row)
    {
        std::copy_n(full.source.data() + (input.y + row) * full.sourceStride + input.x * 4,
                    input.width * 4,
                    region.source.data() + row * region.sourceStride);
    }
    ASSERT_TRUE(region.masked({adjustments, {Width, Height}, input}, params, 4).hasValue());
    for (std::uint32_t row = 0; row < core.height; ++row)
    {
        const auto* actual = region.destination.data() + (row + halo) * region.destinationStride + halo * 4;
        const auto* expected = full.destination.data() + (row + core.y) * full.destinationStride + core.x * 4;
        EXPECT_TRUE(std::equal(actual, actual + core.width * 4, expected));
    }
}

TEST(LocalExposureDevelopTest, RejectsMalformedZeroEffectFieldBeforeWriting)
{
    std::vector<LocalExposureAdjustment> invalid{
        {types::LinearGradientMask{{0.5, 0.5}, {0.5, 0.5}, false}, 0.0F},
        {types::RadialGradientMask{{0.5, 0.5}, 0.0, 0.2, 0.0, 1.0, false}, 0.0F},
        {types::RadialGradientMask{{0.5, 0.5}, 0.2, 0.2, 0.0, 1.1, false}, 0.0F},
        fullCoverage(std::numeric_limits<float>::quiet_NaN()),
        fullCoverage(std::numeric_limits<float>::infinity()),
        {types::LinearGradientMask{{0.0, 0.0}, {std::numeric_limits<double>::max(), 1.0}, false}, 0.0F}};
    for (const auto& adjustment : invalid)
    {
        DevelopTestPixels pixels;
        const auto input = pixels.source;
        const std::array adjustments{adjustment};
        const auto result = pixels.masked({adjustments, {67, 131}, {0, 0, 67, 131}});
        ASSERT_TRUE(result.hasError());
        EXPECT_EQ(result.error().code, DevelopProcessingErrorCode::InvalidLocalExposureField);
        EXPECT_EQ(pixels.source, input);
        EXPECT_TRUE(
            std::all_of(pixels.destination.begin(), pixels.destination.end(), [](auto v) { return v == 0xCD; }));
    }
}

TEST(LocalExposureDevelopTest, RejectsInvalidRegionWithoutChangingExistingErrorPrecedence)
{
    DevelopTestPixels pixels(3, 2);
    for (const auto field : {LocalExposureFieldView{{}, {0, 2}, {0, 0, 3, 2}},
                             LocalExposureFieldView{{}, {3, 2}, {0, 0, 2, 2}},
                             LocalExposureFieldView{{}, {3, 2}, {1, 0, 3, 2}},
                             LocalExposureFieldView{{}, {3, 2}, {std::numeric_limits<std::uint32_t>::max(), 0, 3, 2}}})
    {
        const auto result = pixels.masked(field);
        ASSERT_TRUE(result.hasError());
        EXPECT_EQ(result.error().code, DevelopProcessingErrorCode::InvalidLocalExposureRegion);
    }
    const auto invalidGrant = pixels.masked({{}, {3, 2}, {0, 0, 3, 2}}, {}, 0);
    ASSERT_TRUE(invalidGrant.hasError());
    EXPECT_EQ(invalidGrant.error().code, DevelopProcessingErrorCode::InvalidExecutionGrant);
    const auto alias = applyDevelop(*image::ConstRgba8ImageView::create(3, 2, pixels.sourceStride, pixels.source),
                                    *image::MutableRgba8ImageView::create(3, 2, pixels.sourceStride, pixels.source),
                                    {},
                                    LocalExposureFieldView{{}, {3, 2}, {0, 0, 3, 2}},
                                    1);
    ASSERT_TRUE(alias.hasError());
    EXPECT_EQ(alias.error().code, DevelopProcessingErrorCode::AliasedStorage);
    EXPECT_TRUE(std::all_of(pixels.destination.begin(), pixels.destination.end(), [](auto v) { return v == 0xCD; }));
}

TEST(LocalExposureDevelopTest, AccumulatesOverlapsBeforeExponentiationAndPreservesCancellation)
{
    const std::array adjustments{fullCoverage(1e30F), fullCoverage(-1e30F)};
    DevelopTestPixels actual;
    ASSERT_TRUE(actual.masked({adjustments, {67, 131}, {0, 0, 67, 131}}).hasValue());
    DevelopTestPixels expected;
    ASSERT_TRUE(expected.global().hasValue());
    EXPECT_EQ(actual.logical(), expected.logical());
}

TEST(LocalExposureDevelopTest, ReportsNonFiniteGainAndFloatResultButAllowsUnderflow)
{
    for (const float ev : {1024.0F, 200.0F})
    {
        DevelopTestPixels pixels(1, 1);
        std::fill_n(pixels.source.begin(), 3, 128);
        const std::array adjustments{fullCoverage(ev)};
        const auto input = pixels.source;
        const auto result = pixels.masked({adjustments, {1, 1}, {0, 0, 1, 1}});
        ASSERT_TRUE(result.hasError());
        EXPECT_EQ(result.error().code, DevelopProcessingErrorCode::NonFiniteLocalExposure);
        EXPECT_EQ(pixels.source, input);
    }
    DevelopTestPixels dark(1, 1);
    const std::array adjustment{fullCoverage(-1e30F)};
    ASSERT_TRUE(dark.masked({adjustment, {1, 1}, {0, 0, 1, 1}}).hasValue());
    EXPECT_EQ(dark.destination[0], 0);
    EXPECT_EQ(dark.destination[1], 0);
    EXPECT_EQ(dark.destination[2], 0);
    dark.expectAlphaAndPadding();
}

TEST(LocalExposureDevelopTest, ReportsNonFiniteGainFromNeighborhoodWorkers)
{
    const std::array adjustments{fullCoverage(1024.0F)};
    types::DevelopParams params;
    params.clarity = 0.3F;
    for (const int permits : {1, 4})
    {
        DevelopTestPixels pixels;
        const auto input = pixels.source;
        const auto result = pixels.masked({adjustments, {67, 131}, {0, 0, 67, 131}}, params, permits);
        ASSERT_TRUE(result.hasError());
        EXPECT_EQ(result.error().code, DevelopProcessingErrorCode::NonFiniteLocalExposure);
        EXPECT_EQ(pixels.source, input);
    }
}

TEST(LocalExposureDevelopTest, PreservesSubnormalRadiusCenterForOffsetSinglePixelRegion)
{
    DevelopTestPixels pixels(1, 1);
    const auto tiny = std::numeric_limits<double>::denorm_min();
    const std::array<LocalExposureAdjustment, 1> adjustments{
        LocalExposureAdjustment{types::RadialGradientMask{{0.5, 0.5}, tiny, tiny, 0.0, 1.0, false}, 0.5F}};
    ASSERT_TRUE(pixels.masked({adjustments, {3, 1}, {1, 0, 1, 1}}).hasValue());
    const auto prepared = detail::prepareLocalExposureField({adjustments, {3, 1}, {1, 0, 1, 1}}, 1, 1);
    ASSERT_TRUE(prepared.hasValue());
    const auto actual = detail::calculateLocalExposureGain(prepared.value(), 0, 0);
    ASSERT_TRUE(actual.hasValue());
    EXPECT_EQ(actual.value(), referenceGain(adjustments, {3, 1, 1.5, 0.5}));
}

TEST(LocalExposureDevelopTest, ReorderingKeepsNumericalGainWithinRecordedTolerance)
{
    auto forward = mixedField();
    auto reversed = forward;
    std::reverse(reversed.begin(), reversed.end());
    const auto a = detail::prepareLocalExposureField({forward, {67, 131}, {0, 0, 67, 131}}, 67, 131);
    const auto b = detail::prepareLocalExposureField({reversed, {67, 131}, {0, 0, 67, 131}}, 67, 131);
    ASSERT_TRUE(a.hasValue());
    ASSERT_TRUE(b.hasValue());
    for (std::uint32_t row = 0; row < 131; ++row)
    {
        for (std::uint32_t column = 0; column < 67; ++column)
        {
            const auto gainA = detail::calculateLocalExposureGain(a.value(), column, row);
            const auto gainB = detail::calculateLocalExposureGain(b.value(), column, row);
            ASSERT_TRUE(gainA.hasValue());
            ASSERT_TRUE(gainB.hasValue());
            EXPECT_NEAR(gainA.value(), gainB.value(), 1e-12);
        }
    }
}

TEST(LocalExposureGridDevelopTest, ScaledHaloSamplesMatchLm1OracleAndReorderedSum)
{
    auto adjustments = mixedField();
    adjustments.push_back({types::LinearGradientMask{{0.7, -0.2}, {0.1, 1.2}, true}, -0.7F});
    adjustments.push_back({types::RadialGradientMask{{0.5, 0.5}, 0.3, 0.2, 1e100, 1.0, false}, 0.35F});
    auto reversed = adjustments;
    std::reverse(reversed.begin(), reversed.end());
    const LocalExposureSamplingGrid grid{{117, 239, 143, 197}, {43, 67}, {3, 5, 43, 67}};
    const auto prepared = detail::prepareLocalExposureGridField({adjustments, {1001, 751}, grid}, 49, 77);
    const auto reordered = detail::prepareLocalExposureGridField({reversed, {1001, 751}, grid}, 49, 77);
    ASSERT_TRUE(prepared.hasValue());
    ASSERT_TRUE(reordered.hasValue());
    for (std::uint32_t row = 0; row < 77; ++row)
    {
        for (std::uint32_t column = 0; column < 49; ++column)
        {
            const auto actual = detail::calculateLocalExposureGain(prepared.value(), column, row);
            const auto other = detail::calculateLocalExposureGain(reordered.value(), column, row);
            ASSERT_TRUE(actual.hasValue());
            ASSERT_TRUE(other.hasValue());
            const double x = 117.0 + (static_cast<double>(column) - 3.0 + 0.5) * 143.0 / 43.0;
            const double y = 239.0 + (static_cast<double>(row) - 5.0 + 0.5) * 197.0 / 67.0;
            EXPECT_NEAR(actual.value(), referenceGain(adjustments, {1001, 751, x, y}), 1e-12);
            EXPECT_NEAR(actual.value(), other.value(), 1e-12);
        }
    }
    EXPECT_TRUE(detail::calculateLocalExposureGain(prepared.value(), 49, 0).hasError());
    EXPECT_TRUE(detail::calculateLocalExposureGain(prepared.value(), 0, 77).hasError());
    const auto edges =
        detail::prepareLocalExposureGridField({adjustments, {4, 4}, {{1, 1, 2, 2}, {1, 1}, {1, 1, 1, 1}}}, 3, 3);
    ASSERT_TRUE(edges.hasValue());
    for (const std::uint32_t row : {0U, 2U})
    {
        for (const std::uint32_t column : {0U, 2U})
        {
            const auto gain = detail::calculateLocalExposureGain(edges.value(), column, row);
            ASSERT_TRUE(gain.hasValue());
            EXPECT_NEAR(gain.value(), referenceGain(adjustments, {4, 4, column * 2.0, row * 2.0}), 1e-12);
        }
    }
}

TEST(LocalExposureGridDevelopTest, NativeGridPreservesBytesAcrossGlobalMatrixAndSubnormalRadius)
{
    const auto adjustments = mixedField();
    const LocalExposureSamplingGrid grid{{18, 36, 53, 101}, {53, 101}, {5, 7, 53, 101}};
    for (const auto& item : test::globalDevelopCases())
    {
        for (const int permits : {1, 4})
        {
            SCOPED_TRACE(item.name);
            DevelopTestPixels native;
            DevelopTestPixels actual;
            const auto input = actual.source;
            ASSERT_TRUE(native.masked({adjustments, {101, 211}, {13, 29, 67, 131}}, item.params, permits).hasValue());
            ASSERT_TRUE(actual.sampled({adjustments, {101, 211}, grid}, item.params, permits).hasValue());
            EXPECT_EQ(actual.logical(), native.logical());
            EXPECT_EQ(actual.source, input);
            actual.expectAlphaAndPadding();
        }
    }
    const auto tiny = std::numeric_limits<double>::denorm_min();
    const std::array<LocalExposureAdjustment, 1> small{
        LocalExposureAdjustment{types::RadialGradientMask{{0.5, 0.5}, tiny, tiny, 0.0, 1.0, false}, 0.5F}};
    DevelopTestPixels native(1, 1);
    DevelopTestPixels actual(1, 1);
    ASSERT_TRUE(native.masked({small, {3, 1}, {1, 0, 1, 1}}).hasValue());
    ASSERT_TRUE(actual.sampled({small, {3, 1}, {{1, 0, 1, 1}, {1, 1}, {0, 0, 1, 1}}}).hasValue());
    EXPECT_EQ(actual.logical(), native.logical());
}

TEST(LocalExposureGridDevelopTest, EmptyAndZeroFieldsPreserveGlobalMatrixAndOwnership)
{
    const std::array<LocalExposureAdjustment, 1> zero{fullCoverage(0.0F)};
    const LocalExposureSamplingGrid grid{{211, 213, 269, 391}, {61, 117}, {3, 7, 61, 117}};
    for (const auto& item : test::globalDevelopCases())
    {
        for (const int permits : {1, 4})
        {
            SCOPED_TRACE(item.name);
            DevelopTestPixels reference;
            ASSERT_TRUE(reference.global(item.params, permits).hasValue());
            for (const auto adjustments :
                 {std::span<const LocalExposureAdjustment>{}, std::span<const LocalExposureAdjustment>{zero}})
            {
                DevelopTestPixels actual;
                const auto input = actual.source;
                ASSERT_TRUE(actual.sampled({adjustments, {1001, 1001}, grid}, item.params, permits).hasValue());
                EXPECT_EQ(actual.logical(), reference.logical());
                EXPECT_EQ(actual.source, input);
                actual.expectAlphaAndPadding();
            }
        }
    }
}

TEST(LocalExposureGridDevelopTest, KeepsHslAndFullNeighborhoodChainWithEquivalentPermits)
{
    const auto adjustments = mixedField();
    const LocalExposureSamplingGrid grid{{211, 213, 269, 391}, {61, 117}, {3, 7, 61, 117}};
    const auto combined = test::globalDevelopCases()[6].params;
    auto point = combined;
    point.luminanceNoiseReduction = 0.0F;
    point.colorNoiseReduction = 0.0F;
    point.clarity = 0.0F;
    point.sharpeningAmount = 0.0F;
    DevelopTestPixels pointResult;
    ASSERT_TRUE(pointResult.sampled({adjustments, {1001, 1001}, grid}, point).hasValue());
    auto beforeHsl = point;
    beforeHsl.hsl = {};
    DevelopTestPixels local;
    ASSERT_TRUE(local.sampled({adjustments, {1001, 1001}, grid}, beforeHsl).hasValue());
    types::DevelopParams hsl;
    hsl.hsl = point.hsl;
    DevelopTestPixels afterHsl;
    afterHsl.useOutputAsSource(local);
    ASSERT_TRUE(afterHsl.global(hsl).hasValue());
    EXPECT_EQ(afterHsl.logical(), pointResult.logical());
    types::DevelopParams spatial;
    spatial.luminanceNoiseReduction = combined.luminanceNoiseReduction;
    spatial.colorNoiseReduction = combined.colorNoiseReduction;
    spatial.clarity = combined.clarity;
    spatial.sharpeningAmount = combined.sharpeningAmount;
    spatial.sharpeningRadius = combined.sharpeningRadius;
    spatial.sharpeningDetail = combined.sharpeningDetail;
    spatial.sharpeningMasking = combined.sharpeningMasking;
    DevelopTestPixels expected;
    expected.useOutputAsSource(pointResult);
    ASSERT_TRUE(expected.global(spatial).hasValue());
    DevelopTestPixels unmasked;
    ASSERT_TRUE(unmasked.global(combined).hasValue());
    for (const int permits : {1, 4})
    {
        DevelopTestPixels actual;
        const auto input = actual.source;
        ASSERT_TRUE(actual.sampled({adjustments, {1001, 1001}, grid}, combined, permits).hasValue());
        EXPECT_EQ(actual.logical(), expected.logical());
        EXPECT_NE(actual.logical(), unmasked.logical());
        EXPECT_EQ(actual.source, input);
        actual.expectAlphaAndPadding();
    }
}

TEST(LocalExposureGridDevelopTest, SameInputHaloPartitionPreservesScaledGridCore)
{
    constexpr std::uint32_t Width = 72;
    constexpr std::uint32_t Height = 138;
    const types::PixelRect core{12, 52, 28, 56};
    const auto adjustments = mixedField();
    const auto params = test::globalDevelopCases()[6].params;
    const auto halo = requiredDevelopInputHalo(params);
    ASSERT_LE(halo, core.x);
    ASSERT_LE(halo, core.y);
    ASSERT_LE(core.x + core.width + halo, Width);
    ASSERT_LE(core.y + core.height + halo, Height);
    const types::PixelRect input{core.x - halo, core.y - halo, core.width + 2 * halo, core.height + 2 * halo};
    const LocalExposureSamplingGrid whole{{117, 239, 180, 483}, {Width, Height}, {0, 0, Width, Height}};
    const LocalExposureSamplingGrid partial{{147, 421, 70, 196}, {28, 56}, {halo, halo, 28, 56}};
    for (const int permits : {1, 4})
    {
        DevelopTestPixels full(Width, Height);
        const auto source = full.source;
        ASSERT_TRUE(full.sampled({adjustments, {1001, 751}, whole}, params, permits).hasValue());
        DevelopTestPixels region(input.width, input.height);
        for (std::uint32_t row = 0; row < input.height; ++row)
        {
            std::copy_n(full.source.data() + (input.y + row) * full.sourceStride + input.x * 4,
                        input.width * 4,
                        region.source.data() + row * region.sourceStride);
        }
        const auto regionSource = region.source;
        ASSERT_TRUE(region.sampled({adjustments, {1001, 751}, partial}, params, permits).hasValue());
        for (std::uint32_t row = 0; row < core.height; ++row)
        {
            const auto* actual = region.destination.data() + (row + halo) * region.destinationStride + halo * 4;
            const auto* expected = full.destination.data() + (row + core.y) * full.destinationStride + core.x * 4;
            EXPECT_TRUE(std::equal(actual, actual + core.width * 4, expected));
        }
        EXPECT_EQ(full.source, source);
        EXPECT_EQ(region.source, regionSource);
        region.expectAlphaAndPadding();
    }
}

TEST(LocalExposureGridDevelopTest, RejectsMalformedGridsBeforeWritingEvenWithoutEffectiveMasks)
{
    const auto maximum = std::numeric_limits<std::uint32_t>::max();
    const LocalExposureGridFieldView valid{{}, {101, 101}, {{10, 20, 9, 8}, {3, 2}, {1, 1, 3, 2}}};
    std::vector<LocalExposureGridFieldView> invalid;
    auto add = [&](auto mutate) {
        auto field = valid;
        mutate(field);
        invalid.push_back(field);
    };
    add([](auto& f) { f.canonicalFullGeometry.width = 0; });
    add([](auto& f) { f.canonicalFullGeometry.height = 0; });
    add([](auto& f) { f.grid.canonicalRegion.width = 0; });
    add([](auto& f) { f.grid.canonicalRegion.height = 0; });
    add([&](auto& f) { f.grid.canonicalRegion.x = maximum; });
    add([&](auto& f) { f.grid.canonicalRegion.width = maximum; });
    add([&](auto& f) { f.grid.canonicalRegion.y = maximum; });
    add([&](auto& f) { f.grid.canonicalRegion.height = maximum; });
    add([](auto& f) { f.grid.outputSize.width = 0; });
    add([](auto& f) { f.grid.outputSize.height = 0; });
    add([](auto& f) { f.grid.canonicalRegion.width = 2; });
    add([](auto& f) { f.grid.canonicalRegion.height = 1; });
    add([](auto& f) { f.grid.outputInInput.width = 2; });
    add([](auto& f) { f.grid.outputInInput.height = 1; });
    add([&](auto& f) { f.grid.outputInInput.x = maximum; });
    add([&](auto& f) { f.grid.outputInInput.y = maximum; });
    add([](auto& f) { f.grid.outputInInput.x = 3; });
    add([](auto& f) { f.grid.outputInInput.y = 3; });
    add([](auto& f) { f.grid.canonicalRegion.x = 0; });
    add([](auto& f) { f.grid.canonicalRegion.y = 0; });
    add([](auto& f) { f.grid.canonicalRegion.x = 92; });
    add([](auto& f) { f.grid.canonicalRegion.y = 93; });
    const std::array<LocalExposureAdjustment, 1> zero{fullCoverage(0.0F)};
    for (auto field : invalid)
    {
        for (const auto adjustments :
             {std::span<const LocalExposureAdjustment>{}, std::span<const LocalExposureAdjustment>{zero}})
        {
            field.adjustments = adjustments;
            DevelopTestPixels pixels(5, 4);
            const auto input = pixels.source;
            const auto result = pixels.sampled(field);
            ASSERT_TRUE(result.hasError());
            EXPECT_EQ(result.error().code, DevelopProcessingErrorCode::InvalidLocalExposureRegion);
            EXPECT_EQ(pixels.source, input);
            EXPECT_TRUE(
                std::all_of(pixels.destination.begin(), pixels.destination.end(), [](auto v) { return v == 0xCD; }));
        }
    }
    EXPECT_TRUE(detail::prepareLocalExposureGridField(valid, 0, 4).hasError());
    EXPECT_TRUE(detail::prepareLocalExposureGridField(valid, 5, 0).hasError());
    EXPECT_TRUE(detail::prepareLocalExposureGridField(valid, maximum, maximum).hasError());
}

TEST(LocalExposureGridDevelopTest, PreservesValidationPrecedenceAndRejectsInvalidZeroEffectAdjustments)
{
    const std::array<LocalExposureAdjustment, 4> invalid{
        LocalExposureAdjustment{types::LinearGradientMask{{0.5, 0.5}, {0.5, 0.5}, false}, 0.0F},
        LocalExposureAdjustment{types::RadialGradientMask{{0.5, 0.5}, 0.0, 0.2, 0.0, 1.0, false}, 0.0F},
        fullCoverage(std::numeric_limits<float>::quiet_NaN()),
        LocalExposureAdjustment{types::LinearGradientMask{{0.0, 0.0}, {std::numeric_limits<double>::max(), 1.0}, false},
                                0.0F}};
    const LocalExposureSamplingGrid grid{{10, 20, 9, 8}, {3, 2}, {1, 1, 3, 2}};
    for (const auto& item : invalid)
    {
        DevelopTestPixels pixels(5, 4);
        const std::array adjustments{item};
        const auto source = pixels.source;
        const auto result = pixels.sampled({adjustments, {101, 101}, grid});
        ASSERT_TRUE(result.hasError());
        EXPECT_EQ(result.error().code, DevelopProcessingErrorCode::InvalidLocalExposureField);
        EXPECT_EQ(pixels.source, source);
        EXPECT_TRUE(
            std::all_of(pixels.destination.begin(), pixels.destination.end(), [](auto v) { return v == 0xCD; }));
    }
    DevelopTestPixels pixels(5, 4);
    const auto source = *image::ConstRgba8ImageView::create(5, 4, pixels.sourceStride, pixels.source);
    const auto destination = *image::MutableRgba8ImageView::create(5, 4, pixels.destinationStride, pixels.destination);
    const LocalExposureGridFieldView bad{{}, {0, 0}, grid};
    const auto mismatch = applyDevelop(
        source, *image::MutableRgba8ImageView::create(4, 4, pixels.destinationStride, pixels.destination), {}, bad, 0);
    ASSERT_TRUE(mismatch.hasError());
    EXPECT_EQ(mismatch.error().code, DevelopProcessingErrorCode::GeometryMismatch);
    const auto alias = applyDevelop(
        source, *image::MutableRgba8ImageView::create(5, 4, pixels.sourceStride, pixels.source), {}, bad, 0);
    ASSERT_TRUE(alias.hasError());
    EXPECT_EQ(alias.error().code, DevelopProcessingErrorCode::AliasedStorage);
    types::DevelopParams invalidParams;
    invalidParams.exposureEv = std::numeric_limits<float>::quiet_NaN();
    const auto params = applyDevelop(source, destination, invalidParams, bad, 0);
    ASSERT_TRUE(params.hasError());
    EXPECT_EQ(params.error().code, DevelopProcessingErrorCode::InvalidParameters);
    const auto grant = pixels.sampled(bad, {}, 0);
    ASSERT_TRUE(grant.hasError());
    EXPECT_EQ(grant.error().code, DevelopProcessingErrorCode::InvalidExecutionGrant);
    EXPECT_TRUE(std::all_of(pixels.destination.begin(), pixels.destination.end(), [](auto v) { return v == 0xCD; }));
}

TEST(LocalExposureGridDevelopTest, PreservesCancellationUnderflowAndComputationalFailureMeaning)
{
    const LocalExposureSamplingGrid grid{{10, 20, 9, 8}, {3, 2}, {1, 1, 3, 2}};
    const std::array cancel{fullCoverage(1e30F), fullCoverage(-1e30F)};
    DevelopTestPixels reference(5, 4);
    DevelopTestPixels actual(5, 4);
    ASSERT_TRUE(reference.global().hasValue());
    ASSERT_TRUE(actual.sampled({cancel, {101, 101}, grid}).hasValue());
    EXPECT_EQ(actual.logical(), reference.logical());
    for (const float ev : {1024.0F, 200.0F})
    {
        DevelopTestPixels pixels(5, 4);
        std::fill_n(pixels.source.begin(), 3, 128);
        const auto input = pixels.source;
        const std::array adjustments{fullCoverage(ev)};
        const auto result = pixels.sampled({adjustments, {101, 101}, grid});
        ASSERT_TRUE(result.hasError());
        EXPECT_EQ(result.error().code, DevelopProcessingErrorCode::NonFiniteLocalExposure);
        EXPECT_EQ(pixels.source, input);
    }
    const std::array darkField{fullCoverage(-1e30F)};
    DevelopTestPixels dark(5, 4);
    ASSERT_TRUE(dark.sampled({darkField, {101, 101}, grid}).hasValue());
    const auto bytes = dark.logical();
    for (std::size_t i = 0; i < bytes.size(); i += 4)
    {
        EXPECT_EQ(bytes[i], 0);
        EXPECT_EQ(bytes[i + 1], 0);
        EXPECT_EQ(bytes[i + 2], 0);
    }
    dark.expectAlphaAndPadding();
}

}  // namespace
}  // namespace flexraw::core::develop
