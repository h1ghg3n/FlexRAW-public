#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <optional>

#include <gtest/gtest.h>

#include "geometry_processing.h"
#include "owned_rgba8_image.h"

namespace flexraw::core::geometry
{
namespace
{

TEST(GeometryProcessingPortableTest, ResolvesCropWithOutwardRoundingAndClampedDevelopHalo)
{
    const GeometryPlanResult plan = resolveGeometryPlan(10, 8, {0.21, 0.26, 0.79, 0.74}, 2);

    ASSERT_TRUE(plan.hasValue());
    EXPECT_EQ((PixelRect{0, 0, 10, 8}), plan.value().developRegion);
    EXPECT_EQ((PixelRect{2, 2, 6, 4}), plan.value().outputRegion);
}

TEST(GeometryProcessingPortableTest, RejectsInvalidCropBeforePixelPlanning)
{
    const GeometryPlanResult reversed = resolveGeometryPlan(10, 8, {0.8, 0.0, 0.2, 1.0}, 0);
    const GeometryPlanResult emptySource = resolveGeometryPlan(0, 8, {}, 0);

    ASSERT_TRUE(reversed.hasError());
    EXPECT_EQ(GeometryProcessingErrorCode::InvalidCrop, reversed.error().code);
    ASSERT_TRUE(emptySource.hasError());
    EXPECT_EQ(GeometryProcessingErrorCode::UnsupportedGeometry, emptySource.error().code);
}

TEST(GeometryProcessingPortableTest, AppliesLogicalRgbaRegionAcrossRows)
{
    std::optional<image::OwnedRgba8Image> source = image::OwnedRgba8Image::allocate(4, 3);
    std::optional<image::OwnedRgba8Image> destination = image::OwnedRgba8Image::allocate(2, 2);
    ASSERT_TRUE(source.has_value());
    ASSERT_TRUE(destination.has_value());
    for (std::uint32_t row = 0; row < source->height(); ++row)
    {
        for (std::uint32_t column = 0; column < source->width(); ++column)
        {
            source->mutableView().rowBytes(row)[column * 4U] = static_cast<std::uint8_t>(row * 10U + column);
        }
    }

    const GeometryProcessingResult applied =
        applyGeometry(source->constView(), destination->mutableView(), {1, 1, 2, 2});

    ASSERT_TRUE(applied.hasValue());
    EXPECT_EQ(11U, destination->constView().rowBytes(0)[0]);
    EXPECT_EQ(12U, destination->constView().rowBytes(0)[4]);
    EXPECT_EQ(21U, destination->constView().rowBytes(1)[0]);
    EXPECT_EQ(22U, destination->constView().rowBytes(1)[4]);
}

TEST(GeometryProcessingPortableTest, AppliesEachRightAngleRotationToNonSquareImage)
{
    std::optional<image::OwnedRgba8Image> source = image::OwnedRgba8Image::allocate(3, 2);
    ASSERT_TRUE(source.has_value());
    for (std::uint32_t row = 0; row < source->height(); ++row)
    {
        for (std::uint32_t column = 0; column < source->width(); ++column)
        {
            source->mutableView().rowBytes(row)[column * 4U] = static_cast<std::uint8_t>(row * 3U + column + 1U);
        }
    }

    const auto expectRotation = [&source](const types::RightAngleRotation rotation,
                                          const std::uint32_t width,
                                          const std::uint32_t height,
                                          const std::initializer_list<std::uint8_t> expected) {
        std::optional<image::OwnedRgba8Image> destination = image::OwnedRgba8Image::allocate(width, height);
        ASSERT_TRUE(destination.has_value());
        ASSERT_TRUE(applyRightAngleRotation(source->constView(), destination->mutableView(), rotation).hasValue());
        std::size_t index = 0;
        for (std::uint32_t row = 0; row < height; ++row)
        {
            for (std::uint32_t column = 0; column < width; ++column)
            {
                EXPECT_EQ(*(expected.begin() + static_cast<std::ptrdiff_t>(index)),
                          destination->constView().rowBytes(row)[column * 4U]);
                ++index;
            }
        }
    };

    expectRotation(types::RightAngleRotation::None, 3, 2, {1, 2, 3, 4, 5, 6});
    expectRotation(types::RightAngleRotation::Clockwise90, 2, 3, {4, 1, 5, 2, 6, 3});
    expectRotation(types::RightAngleRotation::Rotate180, 3, 2, {6, 5, 4, 3, 2, 1});
    expectRotation(types::RightAngleRotation::CounterClockwise90, 2, 3, {3, 6, 2, 5, 1, 4});
}

TEST(GeometryProcessingPortableTest, RotatesNormalizedCropWithTheCanonicalFrame)
{
    const types::NormalizedCrop crop{0.1, 0.2, 0.7, 0.8};
    const auto expectCrop = [](const types::NormalizedCrop& actual,
                               const double left,
                               const double top,
                               const double right,
                               const double bottom) {
        EXPECT_DOUBLE_EQ(left, actual.left);
        EXPECT_DOUBLE_EQ(top, actual.top);
        EXPECT_DOUBLE_EQ(right, actual.right);
        EXPECT_DOUBLE_EQ(bottom, actual.bottom);
    };

    expectCrop(types::rotateNormalizedCrop(crop, types::RightAngleRotation::Clockwise90), 0.2, 0.1, 0.8, 0.7);
    expectCrop(types::rotateNormalizedCrop(crop, types::RightAngleRotation::Rotate180), 0.3, 0.2, 0.9, 0.8);
    expectCrop(types::rotateNormalizedCrop(crop, types::RightAngleRotation::CounterClockwise90), 0.2, 0.3, 0.8, 0.9);
}

TEST(GeometryProcessingPortableTest, ComposesRightAngleRotationStates)
{
    EXPECT_EQ(types::RightAngleRotation::Rotate180,
              types::composeRightAngleRotation(types::RightAngleRotation::Clockwise90,
                                               types::RightAngleRotation::Clockwise90));
    EXPECT_EQ(types::RightAngleRotation::None,
              types::composeRightAngleRotation(types::RightAngleRotation::Clockwise90,
                                               types::RightAngleRotation::CounterClockwise90));
    EXPECT_EQ(
        types::RightAngleRotation::CounterClockwise90,
        types::composeRightAngleRotation(types::RightAngleRotation::Rotate180, types::RightAngleRotation::Clockwise90));
}

}  // namespace
}  // namespace flexraw::core::geometry
