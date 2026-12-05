#include <cstdlib>
#include <filesystem>
#include <type_traits>
#include <variant>
#include <vector>

#include <png.h>

#include <gtest/gtest.h>

#include "portable_png_processing.h"

namespace flexraw::core::render
{
namespace
{

static_assert(!std::is_copy_constructible_v<PortablePngProcessingResult>);
static_assert(std::is_move_constructible_v<PortablePngProcessingResult>);

TEST(PortablePngProcessingTest, ReturnsDecodeCauseWithoutRequiringDestination)
{
    const PortablePngProcessingResult result = processRawToPng({std::filesystem::path{}, {}});

    ASSERT_TRUE(result.hasError());
    EXPECT_EQ(PortablePngProcessingStage::Decode, result.error().stage);
    EXPECT_TRUE(std::holds_alternative<raw::RawDecodeError>(result.error().cause));
}

TEST(PortablePngProcessingTest, OwnsCompleteRawResultWithPointLocalAndNeighborhoodChain)
{
    const char* const fixture = std::getenv("FLEXRAW_TEST_RAW");
    if (fixture == nullptr || *fixture == '\0')
    {
        GTEST_SKIP() << "Set FLEXRAW_TEST_RAW to an external RAW fixture.";
    }
    PortablePngProcessingRequest request;
    request.inputPath = std::filesystem::path(fixture);
    request.developParams.exposureEv = 0.4F;
    request.developParams.luminanceNoiseReduction = 0.2F;
    request.developParams.clarity = 0.1F;
    request.developParams.sharpeningAmount = 0.3F;
    PortablePngProcessingResult result = processRawToPng(request);
    ASSERT_TRUE(result.hasValue());

    export_::EncodedPng8 owner = std::move(result.value());
    png_image decoded{};
    decoded.version = PNG_IMAGE_VERSION;
    ASSERT_NE(0, png_image_begin_read_from_memory(&decoded, owner.bytes().data(), owner.bytes().size()));
    decoded.format = PNG_FORMAT_RGBA;
    std::vector<std::uint8_t> pixels(PNG_IMAGE_SIZE(decoded));
    const int readResult = png_image_finish_read(&decoded, nullptr, pixels.data(), 0, nullptr);
    EXPECT_EQ(owner.width(), decoded.width);
    EXPECT_EQ(owner.height(), decoded.height);
    EXPECT_GT(owner.width(), 0U);
    EXPECT_GT(owner.height(), 0U);
    png_image_free(&decoded);
    EXPECT_NE(0, readResult);
}

}  // namespace
}  // namespace flexraw::core::render
