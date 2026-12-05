#include <algorithm>
#include <cstdint>
#include <limits>
#include <vector>

#include <gtest/gtest.h>

#include "develop_processing.h"
#include "develop_regression_fixture.h"
#include "preview_projection.h"

namespace flexraw::core::geometry
{
namespace
{

struct Raster
{
    std::uint32_t width;
    std::uint32_t height;
    std::size_t stride;
    std::vector<std::uint8_t> bytes;

    // 목적: padding을 포함한 독립 test storage 생성
    // 입력: extent와 row padding
    // 출력: CD sentinel로 초기화한 raster
    Raster(std::uint32_t w, std::uint32_t h, std::size_t padding = 7)
        : width(w), height(h), stride(static_cast<std::size_t>(w) * 4 + padding), bytes(stride * h, 0xCD)
    {}

    // 목적: public neutral source view 생성
    // 입력: 현재 owned storage
    // 출력: validated immutable view
    image::ConstRgba8ImageView source() const
    {
        return *image::ConstRgba8ImageView::create(width, height, stride, bytes);
    }

    // 목적: public neutral destination view 생성
    // 입력: 현재 owned storage
    // 출력: validated mutable view
    image::MutableRgba8ImageView target()
    {
        return *image::MutableRgba8ImageView::create(width, height, stride, bytes);
    }
};

TEST(PreviewProjectionTest, ResolvesFullCanonicalCropOnceWithRationalDensity)
{
    const auto result = resolvePreviewProjectionPlan({8191, 5463}, {1920, 1280}, {0.1, 0.2, 0.8, 0.9}, 0);
    ASSERT_TRUE(result.hasValue());
    EXPECT_EQ(result.value().canonicalRegion, (PixelRect{819, 1092, 5734, 3825}));
    EXPECT_EQ(result.value().outputSize, (PixelSize{1345, 897}));
    EXPECT_EQ(result.value().inputSize, result.value().outputSize);
    for (const auto rotation : {types::RightAngleRotation::None,
                                types::RightAngleRotation::Clockwise90,
                                types::RightAngleRotation::Rotate180,
                                types::RightAngleRotation::CounterClockwise90})
    {
        const auto full = resolveRightAngleOutputSize(8191, 5463, rotation);
        const auto proxy = resolveRightAngleOutputSize(1920, 1280, rotation);
        ASSERT_TRUE(full.hasValue());
        ASSERT_TRUE(proxy.hasValue());
        const auto plan = resolvePreviewProjectionPlan(full.value(), proxy.value(), {}, 32);
        ASSERT_TRUE(plan.hasValue());
        EXPECT_EQ(plan.value().outputSize, proxy.value());
        EXPECT_EQ(plan.value().inputSize, proxy.value());
        EXPECT_EQ(plan.value().outputInInput, (PixelRect{0, 0, proxy.value().width, proxy.value().height}));
    }
}

TEST(PreviewProjectionTest, PreservesFullProxyIdentityAlphaPaddingAndSource)
{
    Raster source(7, 5), destination(7, 5, 13);
    develop::test::fillDevelopSource(source.bytes, source.width, source.height, source.stride);
    const auto before = source.bytes;
    const auto plan = resolvePreviewProjectionPlan({19, 13}, {7, 5}, {}, 4);
    ASSERT_TRUE(plan.hasValue());
    ASSERT_TRUE(applyPreviewProjection(source.source(), destination.target(), plan.value()).hasValue());
    for (std::uint32_t row = 0; row < source.height; ++row)
    {
        EXPECT_TRUE(std::equal(source.source().rowBytes(row).begin(),
                               source.source().rowBytes(row).end(),
                               destination.source().rowBytes(row).begin()));
        EXPECT_TRUE(std::all_of(destination.bytes.begin() + row * destination.stride + source.width * 4,
                                destination.bytes.begin() + (row + 1) * destination.stride,
                                [](auto value) { return value == 0xCD; }));
    }
    EXPECT_EQ(source.bytes, before);
}

TEST(PreviewProjectionTest, SamplesCentersRatherThanAlignCorners)
{
    Raster source(6, 4);
    for (std::uint32_t y = 0; y < 4; ++y)
    {
        for (std::uint32_t x = 0; x < 6; ++x)
        {
            auto row = source.target().rowBytes(y);
            row[x * 4] = static_cast<std::uint8_t>(20 * x + 40 * y);
            row[x * 4 + 1] = 70;
            row[x * 4 + 2] = 130;
            row[x * 4 + 3] = static_cast<std::uint8_t>(13 + 11 * x + 7 * y);
        }
    }
    const auto plan = resolvePreviewProjectionPlan({12, 8}, {6, 4}, {1.0 / 12, 1.0 / 8, 11.0 / 12, 7.0 / 8}, 0);
    ASSERT_TRUE(plan.hasValue());
    ASSERT_EQ(plan.value().outputSize, (PixelSize{5, 3}));
    Raster destination(5, 3);
    ASSERT_TRUE(applyPreviewProjection(source.source(), destination.target(), plan.value()).hasValue());
    EXPECT_EQ(destination.source().rowBytes(0)[0], 30);
    EXPECT_EQ(destination.source().rowBytes(0)[3], 22);
    EXPECT_EQ(destination.source().rowBytes(2)[16], 190);
    EXPECT_EQ(destination.source().rowBytes(2)[19], 80);
}

TEST(PreviewProjectionTest, UsesProxyNeighborsBeyondCropAndClampsOnlyFullBorder)
{
    Raster source(6, 4);
    for (std::uint32_t y = 0; y < 4; ++y)
    {
        auto row = source.target().rowBytes(y);
        std::fill(row.begin(), row.end(), 0);
        row[2 * 4] = 200;
        row[5 * 4] = 120;
        for (std::uint32_t x = 0; x < 6; ++x)
        {
            row[x * 4 + 3] = 255;
        }
    }
    const auto plan = resolvePreviewProjectionPlan({12, 8}, {6, 4}, {1.0 / 12, 0, 4.0 / 12, 1}, 0);
    ASSERT_TRUE(plan.hasValue());
    Raster destination(plan.value().inputSize.width, plan.value().inputSize.height);
    ASSERT_TRUE(applyPreviewProjection(source.source(), destination.target(), plan.value()).hasValue());
    EXPECT_EQ(destination.source().rowBytes(0)[0], 0);
    EXPECT_EQ(destination.source().rowBytes(0)[4], 25);
    const auto edge = resolvePreviewProjectionPlan({12, 8}, {6, 4}, {11.0 / 12, 0, 1, 1.0 / 8}, 0);
    ASSERT_TRUE(edge.hasValue());
    Raster corner(1, 1);
    ASSERT_TRUE(applyPreviewProjection(source.source(), corner.target(), edge.value()).hasValue());
    EXPECT_EQ(corner.bytes[0], 120);
    EXPECT_EQ(corner.bytes[3], 255);
}

TEST(PreviewProjectionTest, NativeRegionWithHaloIsAnExactCopy)
{
    Raster source(23, 17);
    develop::test::fillDevelopSource(source.bytes, source.width, source.height, source.stride);
    const auto plan = resolvePreviewProjectionPlan({23, 17}, {23, 17}, {5.0 / 23, 4.0 / 17, 16.0 / 23, 12.0 / 17}, 3);
    ASSERT_TRUE(plan.hasValue());
    Raster destination(plan.value().inputSize.width, plan.value().inputSize.height);
    ASSERT_TRUE(applyPreviewProjection(source.source(), destination.target(), plan.value()).hasValue());
    const auto startX = plan.value().canonicalRegion.x - plan.value().outputInInput.x;
    const auto startY = plan.value().canonicalRegion.y - plan.value().outputInInput.y;
    for (std::uint32_t y = 0; y < destination.height; ++y)
    {
        const auto row = source.source().rowBytes(y + startY).subspan(startX * 4, destination.width * 4);
        EXPECT_TRUE(std::equal(row.begin(), row.end(), destination.source().rowBytes(y).begin()));
    }
}

TEST(PreviewProjectionTest, SamplesThinSingleColumnWithoutLosingVerticalCentersOrPadding)
{
    Raster source(2, 5);
    for (std::uint32_t y = 0; y < 5; ++y)
    {
        auto row = source.target().rowBytes(y);
        for (std::uint32_t x = 0; x < 2; ++x)
        {
            row[x * 4] = static_cast<std::uint8_t>(30 * y + 20 * x);
            row[x * 4 + 1] = 30;
            row[x * 4 + 2] = 70;
            row[x * 4 + 3] = static_cast<std::uint8_t>(100 + 100 * x);
        }
    }
    const auto plan = resolvePreviewProjectionPlan({32, 20}, {2, 5}, {0.5, 0.0, 0.53125, 1.0}, 0);
    ASSERT_TRUE(plan.hasValue());
    ASSERT_EQ(plan.value().canonicalRegion, (PixelRect{16, 0, 1, 20}));
    ASSERT_EQ(plan.value().outputSize, (PixelSize{1, 5}));
    Raster destination(1, 5);
    ASSERT_TRUE(applyPreviewProjection(source.source(), destination.target(), plan.value()).hasValue());
    for (std::uint32_t y = 0; y < 5; ++y)
    {
        EXPECT_EQ(destination.source().rowBytes(y)[0], 11 + 30 * y);
        EXPECT_EQ(destination.source().rowBytes(y)[3], 153);
        EXPECT_TRUE(std::all_of(destination.bytes.begin() + y * destination.stride + 4,
                                destination.bytes.begin() + (y + 1) * destination.stride,
                                [](auto value) { return value == 0xCD; }));
    }
}

TEST(PreviewProjectionTest, KeepsSpatialChainHaloOnSameGridAtInteriorAndFourCorners)
{
    Raster source(37, 29);
    develop::test::fillDevelopSource(source.bytes, source.width, source.height, source.stride);
    const auto params = develop::test::globalDevelopCases()[6].params;
    const auto halo = develop::requiredDevelopInputHalo(params);
    for (const auto crop : {types::NormalizedCrop{0.2, 0.2, 0.8, 0.8},
                            {0, 0, 0.4, 0.4},
                            {0.6, 0, 1, 0.4},
                            {0, 0.6, 0.4, 1},
                            {0.6, 0.6, 1, 1}})
    {
        const auto bounded = resolvePreviewProjectionPlan({101, 83}, {37, 29}, crop, halo);
        const auto reference =
            resolvePreviewProjectionPlan({101, 83}, {37, 29}, crop, std::numeric_limits<std::uint32_t>::max());
        ASSERT_TRUE(bounded.hasValue());
        ASSERT_TRUE(reference.hasValue());
        Raster input(bounded.value().inputSize.width, bounded.value().inputSize.height);
        Raster fullInput(reference.value().inputSize.width, reference.value().inputSize.height);
        ASSERT_TRUE(applyPreviewProjection(source.source(), input.target(), bounded.value()).hasValue());
        ASSERT_TRUE(applyPreviewProjection(source.source(), fullInput.target(), reference.value()).hasValue());
        Raster output(input.width, input.height), fullOutput(fullInput.width, fullInput.height);
        ASSERT_TRUE(develop::applyDevelop(input.source(), output.target(), params, 1).hasValue());
        ASSERT_TRUE(develop::applyDevelop(fullInput.source(), fullOutput.target(), params, 4).hasValue());
        const auto roi = bounded.value().outputInInput;
        const auto fullRoi = reference.value().outputInInput;
        for (std::uint32_t y = 0; y < roi.height; ++y)
        {
            const auto row = output.source().rowBytes(roi.y + y).subspan(roi.x * 4, roi.width * 4);
            EXPECT_TRUE(std::equal(
                row.begin(), row.end(), fullOutput.source().rowBytes(fullRoi.y + y).begin() + fullRoi.x * 4));
        }
    }
}

TEST(PreviewProjectionTest, RejectsInvalidOrForgedPlansBeforeWriting)
{
    EXPECT_TRUE(resolvePreviewProjectionPlan({0, 13}, {7, 5}, {}, 0).hasError());
    EXPECT_TRUE(resolvePreviewProjectionPlan({19, 13}, {20, 5}, {}, 0).hasError());
    EXPECT_TRUE(resolvePreviewProjectionPlan({19, 13}, {7, 5}, {0, 0, 0, 1}, 0).hasError());
    const auto maximum = std::numeric_limits<std::uint32_t>::max();
    const auto huge = resolvePreviewProjectionPlan({maximum, maximum}, {maximum, maximum}, {}, maximum);
    ASSERT_TRUE(huge.hasValue());
    EXPECT_EQ(huge.value().inputSize, (PixelSize{maximum, maximum}));
    const auto valid = resolvePreviewProjectionPlan({19, 13}, {7, 5}, {}, 0);
    ASSERT_TRUE(valid.hasValue());
    Raster source(7, 5), destination(7, 5);
    const auto before = destination.bytes;
    auto forged = valid.value();
    ++forged.outputInInput.x;
    EXPECT_TRUE(applyPreviewProjection(source.source(), destination.target(), forged).hasError());
    EXPECT_EQ(destination.bytes, before);
    EXPECT_EQ(applyPreviewProjection(source.source(), source.target(), valid.value()).error().code,
              GeometryProcessingErrorCode::AliasedStorage);
    Raster wrongSize(6, 5);
    EXPECT_EQ(applyPreviewProjection(source.source(), wrongSize.target(), valid.value()).error().code,
              GeometryProcessingErrorCode::GeometryMismatch);
}

}  // namespace
}  // namespace flexraw::core::geometry
