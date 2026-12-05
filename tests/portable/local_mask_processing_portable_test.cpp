#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <limits>
#include <numbers>

#include <gtest/gtest.h>

#include "local_mask_processing.h"

namespace flexraw::core::develop
{
namespace
{

TEST(LocalMaskProcessingTest, LinearCoverageClampsAtBothEndsAndInverts)
{
    LinearGradientMask mask;
    for (const auto& [x, expected] :
         std::array<std::array<double, 2>, 5>{{{0.0, 0.0}, {100.0, 0.0}, {200.0, 0.5}, {300.0, 1.0}, {400.0, 1.0}}})
    {
        mask.inverted = false;
        const auto result = calculateLocalMaskCoverage(mask, {400, 200, x, 100.0});
        ASSERT_TRUE(result.hasValue());
        EXPECT_DOUBLE_EQ(result.value(), expected);
        mask.inverted = true;
        const auto inverted = calculateLocalMaskCoverage(mask, {400, 200, x, 100.0});
        ASSERT_TRUE(inverted.hasValue());
        EXPECT_DOUBLE_EQ(inverted.value(), 1.0 - expected);
    }
}

TEST(LocalMaskProcessingTest, UsesPhysicalPixelMetricForNonSquareFrames)
{
    const LinearGradientMask mask{{0.25, 0.25}, {0.75, 0.75}};
    const auto result = calculateLocalMaskCoverage(mask, {6000, 4000, 4500.0, 1000.0});
    ASSERT_TRUE(result.hasValue());
    EXPECT_NEAR(result.value(), 9.0 / 13.0, 1e-12);
}

TEST(LocalMaskProcessingTest, SupportsFiniteOffCanvasAnchorsWithoutClampingThem)
{
    const LinearGradientMask linear{{-0.5, 0.5}, {1.5, 0.5}};
    const auto result = calculateLocalMaskCoverage(linear, {400, 200, 0.0, 100.0});
    ASSERT_TRUE(result.hasValue());
    EXPECT_DOUBLE_EQ(result.value(), 0.25);

    const RadialGradientMask radial{{-0.25, 0.5}, 0.5, 0.5};
    const auto radialResult = calculateLocalMaskCoverage(radial, {400, 200, 0.0, 100.0});
    ASSERT_TRUE(radialResult.hasValue());
    EXPECT_DOUBLE_EQ(radialResult.value(), 0.5);
}

TEST(LocalMaskProcessingTest, RadialCoverageHasSmoothFeatherAndOptionalHardBoundary)
{
    RadialGradientMask mask;
    for (const auto& [x, expected] : std::array<std::array<double, 2>, 6>{
             {{200.0, 1.0}, {225.0, 0.84375}, {250.0, 0.5}, {275.0, 0.15625}, {300.0, 0.0}, {350.0, 0.0}}})
    {
        const auto result = calculateLocalMaskCoverage(mask, {400, 200, x, 100.0});
        ASSERT_TRUE(result.hasValue());
        EXPECT_DOUBLE_EQ(result.value(), expected);
    }
    mask.feather = 0.25;
    const auto inner = calculateLocalMaskCoverage(mask, {400, 200, 275.0, 100.0});
    const auto halfway = calculateLocalMaskCoverage(mask, {400, 200, 287.5, 100.0});
    ASSERT_TRUE(inner.hasValue());
    ASSERT_TRUE(halfway.hasValue());
    EXPECT_DOUBLE_EQ(inner.value(), 1.0);
    EXPECT_DOUBLE_EQ(halfway.value(), 0.5);

    mask.feather = 0.0;
    for (const auto& [x, expected] : std::array<std::array<double, 2>, 3>{{{200.0, 1.0}, {300.0, 1.0}, {300.5, 0.0}}})
    {
        const auto result = calculateLocalMaskCoverage(mask, {400, 200, x, 100.0});
        ASSERT_TRUE(result.hasValue());
        EXPECT_DOUBLE_EQ(result.value(), expected);
    }
}

TEST(LocalMaskProcessingTest, RotatesEllipseInPixelSpaceAndInvertsCoverage)
{
    RadialGradientMask mask{{0.5, 0.5}, 0.25, 0.1};
    const auto original = calculateLocalMaskCoverage(mask, {400, 200, 200.0, 150.0});
    ASSERT_TRUE(original.hasValue());
    EXPECT_DOUBLE_EQ(original.value(), 0.0);
    mask.rotationRadians = std::numbers::pi / 2.0;
    const auto rotated = calculateLocalMaskCoverage(mask, {400, 200, 200.0, 150.0});
    ASSERT_TRUE(rotated.hasValue());
    EXPECT_NEAR(rotated.value(), 0.5, 1e-12);
    mask.inverted = true;
    const auto inverted = calculateLocalMaskCoverage(mask, {400, 200, 200.0, 150.0});
    ASSERT_TRUE(inverted.hasValue());
    EXPECT_DOUBLE_EQ(rotated.value() + inverted.value(), 1.0);
}

TEST(LocalMaskProcessingTest, PositiveEllipseAngleIsClockwiseWithDownwardY)
{
    RadialGradientMask mask{{0.5, 0.5}, 0.25, 0.1, std::numbers::pi / 4.0};
    const double offset = 50.0 / std::sqrt(2.0);
    const auto clockwise = calculateLocalMaskCoverage(mask, {400, 200, 200.0 + offset, 100.0 + offset});
    ASSERT_TRUE(clockwise.hasValue());
    EXPECT_NEAR(clockwise.value(), 0.5, 1e-12);
    mask.rotationRadians = -std::numbers::pi / 4.0;
    const auto counterclockwise = calculateLocalMaskCoverage(mask, {400, 200, 200.0 + offset, 100.0 + offset});
    ASSERT_TRUE(counterclockwise.hasValue());
    EXPECT_DOUBLE_EQ(counterclockwise.value(), 0.0);
}

TEST(LocalMaskProcessingTest, PreservesCoverageAcrossResolutionAndCanonicalRotation)
{
    const LinearGradientMask linear{{0.25, 0.25}, {0.75, 0.75}};
    const LinearGradientMask rotatedLinear{{0.75, 0.25}, {0.25, 0.75}};
    const auto full = calculateLocalMaskCoverage(linear, {6000, 4000, 4500.0, 1000.0});
    const auto small = calculateLocalMaskCoverage(linear, {1500, 1000, 1125.0, 250.0});
    const auto rotated = calculateLocalMaskCoverage(rotatedLinear, {4000, 6000, 3000.0, 4500.0});
    ASSERT_TRUE(full.hasValue());
    ASSERT_TRUE(small.hasValue());
    ASSERT_TRUE(rotated.hasValue());
    EXPECT_NEAR(full.value(), small.value(), 1e-12);
    EXPECT_NEAR(full.value(), rotated.value(), 1e-12);

    const RadialGradientMask radial{{0.5, 0.5}, 0.25, 0.1};
    const RadialGradientMask rotatedRadial{{0.5, 0.5}, 0.5, 0.05, std::numbers::pi / 2.0};
    const auto radialFull = calculateLocalMaskCoverage(radial, {400, 200, 250.0, 100.0});
    const auto radialSmall = calculateLocalMaskCoverage(radial, {200, 100, 125.0, 50.0});
    const auto radialRotated = calculateLocalMaskCoverage(rotatedRadial, {200, 400, 100.0, 250.0});
    ASSERT_TRUE(radialFull.hasValue());
    ASSERT_TRUE(radialSmall.hasValue());
    ASSERT_TRUE(radialRotated.hasValue());
    EXPECT_NEAR(radialFull.value(), radialSmall.value(), 1e-12);
    EXPECT_NEAR(radialFull.value(), radialRotated.value(), 1e-12);
}

TEST(LocalMaskProcessingTest, EvaluatesRegionPixelCentersInAbsoluteSourceCoordinates)
{
    const LinearGradientMask mask{{0.0, 0.0}, {1.0, 0.0}};
    const auto first = calculateLocalMaskCoverage(mask, {8, 6, 2.5, 3.5});
    const auto last = calculateLocalMaskCoverage(mask, {8, 6, 4.5, 3.5});
    ASSERT_TRUE(first.hasValue());
    ASSERT_TRUE(last.hasValue());
    EXPECT_DOUBLE_EQ(first.value(), 2.5 / 8.0);
    EXPECT_DOUBLE_EQ(last.value(), 4.5 / 8.0);
}

TEST(LocalMaskProcessingTest, RejectsInvalidSourceAndSampleForBothShapes)
{
    const double nan = std::numeric_limits<double>::quiet_NaN();
    const double infinity = std::numeric_limits<double>::infinity();
    for (const auto& sample : std::array<LocalMaskSourceSample, 6>{{{0, 10, 0.0, 0.0},
                                                                    {10, 0, 0.0, 0.0},
                                                                    {10, 10, nan, 0.0},
                                                                    {10, 10, 0.0, infinity},
                                                                    {10, 10, -0.5, 0.0},
                                                                    {10, 10, 10.5, 0.0}}})
    {
        const auto linear = calculateLocalMaskCoverage(LinearGradientMask{}, sample);
        const auto radial = calculateLocalMaskCoverage(RadialGradientMask{}, sample);
        ASSERT_TRUE(linear.hasError());
        ASSERT_TRUE(radial.hasError());
        const auto expected = sample.fullWidth == 0 || sample.fullHeight == 0
                                  ? LocalMaskProcessingErrorCode::InvalidSourceGeometry
                                  : LocalMaskProcessingErrorCode::InvalidSamplePoint;
        EXPECT_EQ(linear.error().code, expected);
        EXPECT_EQ(radial.error().code, expected);
    }
}

TEST(LocalMaskProcessingTest, RejectsDegenerateNonFiniteAndOverflowingGeometry)
{
    const double nan = std::numeric_limits<double>::quiet_NaN();
    const double infinity = std::numeric_limits<double>::infinity();
    for (const auto& mask :
         std::array<LinearGradientMask, 4>{{{{0.5, 0.5}, {0.5, 0.5}},
                                            {{nan, 0.5}, {1.0, 0.5}},
                                            {{0.0, 0.0}, {infinity, 1.0}},
                                            {{std::numeric_limits<double>::max(), 0.0}, {0.0, 1.0}}}})
    {
        const auto result = calculateLocalMaskCoverage(mask, {400, 200, 100.0, 100.0});
        ASSERT_TRUE(result.hasError());
        EXPECT_EQ(result.error().code, LocalMaskProcessingErrorCode::InvalidMaskGeometry);
    }
    for (const auto& mask : std::array<RadialGradientMask, 7>{{{{nan, 0.5}},
                                                               {{0.5, 0.5}, 0.0},
                                                               {{0.5, 0.5}, 0.25, -0.25},
                                                               {{0.5, 0.5}, infinity},
                                                               {{0.5, 0.5}, 0.25, 0.25, infinity},
                                                               {{0.5, 0.5}, 0.25, 0.25, 0.0, -0.1},
                                                               {{0.5, 0.5}, 0.25, 0.25, 0.0, 1.1}}})
    {
        const auto result = calculateLocalMaskCoverage(mask, {400, 200, 100.0, 100.0});
        ASSERT_TRUE(result.hasError());
        EXPECT_EQ(result.error().code, LocalMaskProcessingErrorCode::InvalidMaskGeometry);
    }
}

TEST(LocalMaskProcessingTest, WeightsExposureInEvRatherThanBlendingAdjustedPixels)
{
    const auto half = applyLocalExposure(0.25F, 1.0F, 0.5);
    const auto full = applyLocalExposure(0.25F, 1.0F, 1.0);
    const auto negative = applyLocalExposure(0.25F, -1.0F, 1.0);
    ASSERT_TRUE(half.hasValue());
    ASSERT_TRUE(full.hasValue());
    ASSERT_TRUE(negative.hasValue());
    EXPECT_FLOAT_EQ(half.value(), static_cast<float>(0.25 * std::sqrt(2.0)));
    EXPECT_FLOAT_EQ(full.value(), 0.5F);
    EXPECT_FLOAT_EQ(negative.value(), 0.125F);
    EXPECT_NE(half.value(), 0.375F);
}

TEST(LocalMaskProcessingTest, PreservesZeroEffectBitsAndDoesNotClampLinearValues)
{
    for (const float value : {0.0F, -0.0F, 0.25F, -0.25F, 2.0F})
    {
        const auto zeroEv = applyLocalExposure(value, 0.0F, 0.5);
        const auto zeroMask = applyLocalExposure(value, 4.0F, 0.0);
        ASSERT_TRUE(zeroEv.hasValue());
        ASSERT_TRUE(zeroMask.hasValue());
        EXPECT_EQ(std::bit_cast<std::uint32_t>(zeroEv.value()), std::bit_cast<std::uint32_t>(value));
        EXPECT_EQ(std::bit_cast<std::uint32_t>(zeroMask.value()), std::bit_cast<std::uint32_t>(value));
    }
    const auto high = applyLocalExposure(0.75F, 2.0F, 1.0);
    const auto signedValue = applyLocalExposure(-0.25F, 1.0F, 1.0);
    ASSERT_TRUE(high.hasValue());
    ASSERT_TRUE(signedValue.hasValue());
    EXPECT_FLOAT_EQ(high.value(), 3.0F);
    EXPECT_FLOAT_EQ(signedValue.value(), -0.5F);
}

TEST(LocalMaskProcessingTest, RejectsInvalidExposureAndUnrepresentableOutput)
{
    const float nan = std::numeric_limits<float>::quiet_NaN();
    for (const auto& input : std::array<std::array<double, 3>, 5>{
             {{nan, 1.0, 0.5}, {0.25, nan, 0.5}, {0.25, 1.0, nan}, {0.25, 1.0, -0.1}, {0.25, 1.0, 1.1}}})
    {
        const auto result = applyLocalExposure(static_cast<float>(input[0]), static_cast<float>(input[1]), input[2]);
        ASSERT_TRUE(result.hasError());
        EXPECT_EQ(result.error().code, LocalMaskProcessingErrorCode::InvalidExposureParameters);
    }
    for (const auto& input : std::array<std::array<float, 2>, 2>{
             {{std::numeric_limits<float>::max(), 1.0F}, {0.25F, std::numeric_limits<float>::max()}}})
    {
        const auto result = applyLocalExposure(input[0], input[1], 1.0);
        ASSERT_TRUE(result.hasError());
        EXPECT_EQ(result.error().code, LocalMaskProcessingErrorCode::NonFiniteResult);
    }
}

}  // namespace
}  // namespace flexraw::core::develop
