#include <cstdint>
#include <cstring>

#include <QImage>

#include <gtest/gtest.h>

#include "develop_geometry_qt_adapter.h"
#include "develop_qt_adapter.h"
#include "geometry_qt_adapter.h"

namespace flexraw::core::geometry
{
namespace
{

// 목적: crop과 neighborhood equivalence 검증용 deterministic RGBA8 image 생성
// 입력: width/height: image geometry
// 출력: 위치별 channel과 alpha가 다른 RGBA8888 image
[[nodiscard]] QImage makeGeometryTestImage(const int width, const int height)
{
    QImage image(width, height, QImage::Format_RGBA8888);
    for (int row = 0; row < height; ++row)
    {
        auto* pixels = reinterpret_cast<std::uint8_t*>(image.scanLine(row));
        for (int column = 0; column < width; ++column)
        {
            pixels[column * 4] = static_cast<std::uint8_t>((row * 29 + column * 17) % 256);
            pixels[column * 4 + 1] = static_cast<std::uint8_t>((row * 11 + column * 41) % 256);
            pixels[column * 4 + 2] = static_cast<std::uint8_t>((row * 47 + column * 7) % 256);
            pixels[column * 4 + 3] = static_cast<std::uint8_t>((row * 13 + column * 19 + 127) % 256);
        }
    }
    return image;
}

// 목적: QImage metadata와 row padding을 제외하고 logical RGBA pixel equality 검사
// 입력: expected/actual: 같은 geometry의 RGBA8888 image
// 출력: geometry와 각 row의 width * 4 byte에 대한 Google Test assertion
void expectLogicalPixelsEqual(const QImage& expected, const QImage& actual)
{
    ASSERT_EQ(expected.size(), actual.size());
    const std::size_t rowBytes = static_cast<std::size_t>(expected.width()) * 4U;
    for (int row = 0; row < expected.height(); ++row)
    {
        EXPECT_EQ(0, std::memcmp(expected.constScanLine(row), actual.constScanLine(row), rowBytes)) << "row=" << row;
    }
}

TEST(GeometryQtAdapterTest, AppliesCropBeforeNoOpDevelop)
{
    const QImage source = makeGeometryTestImage(8, 6);
    types::DevelopParams params;
    params.crop = {0.25, 0.25, 0.75, 0.75};

    const develop::DevelopImageResult result = qt_adapter::applyDevelopGeometry(source, params);

    ASSERT_TRUE(result.hasValue());
    ASSERT_EQ(QSize(4, 4), result.value().size());
    EXPECT_EQ(source.pixelColor(2, 1), result.value().pixelColor(0, 0));
    EXPECT_EQ(source.pixelColor(5, 4), result.value().pixelColor(3, 3));
}

TEST(GeometryQtAdapterTest, MatchesFullFrameDevelopThenCropForNeighborhoodChain)
{
    const QImage source = makeGeometryTestImage(12, 10);
    types::DevelopParams params;
    params.luminanceNoiseReduction = 0.35F;
    params.colorNoiseReduction = 0.2F;
    params.clarity = 0.4F;
    params.sharpeningAmount = 0.3F;
    params.sharpeningRadius = 2.0F;
    params.crop = {0.25, 0.2, 0.75, 0.8};

    const develop::DevelopImageResult fullFrame = develop::qt_adapter::apply(source, params);
    const develop::DevelopImageResult cropped = qt_adapter::applyDevelopGeometry(source, params);

    ASSERT_TRUE(fullFrame.hasValue());
    ASSERT_TRUE(cropped.hasValue());
    expectLogicalPixelsEqual(fullFrame.value().copy(3, 2, 6, 6), cropped.value());
}

TEST(GeometryQtAdapterTest, AppliesRotationBeforeCanonicalCropAndDevelop)
{
    const QImage source = makeGeometryTestImage(8, 6);
    types::DevelopParams params;
    params.rightAngleRotation = types::RightAngleRotation::Clockwise90;
    params.crop = {0.25, 0.25, 0.75, 0.75};
    params.exposureEv = 0.25F;
    params.luminanceNoiseReduction = 0.35F;
    params.clarity = 0.4F;
    params.sharpeningAmount = 0.3F;
    params.sharpeningRadius = 2.0F;

    const std::optional<QImage> rotated = qt_adapter::applyRightAngleRotation(source, params.rightAngleRotation);
    ASSERT_TRUE(rotated.has_value());
    const develop::DevelopImageResult fullFrame = develop::qt_adapter::apply(*rotated, params);
    const develop::DevelopImageResult result = qt_adapter::applyDevelopGeometry(source, params);

    ASSERT_TRUE(fullFrame.hasValue());
    ASSERT_TRUE(result.hasValue());
    ASSERT_EQ(QSize(4, 4), result.value().size());
    expectLogicalPixelsEqual(fullFrame.value().copy(1, 2, 4, 4), result.value());
}

TEST(GeometryQtAdapterTest, MapsClockwiseRotationPixelsIndependently)
{
    const QImage source = makeGeometryTestImage(3, 2);
    const std::optional<QImage> rotated =
        qt_adapter::applyRightAngleRotation(source, types::RightAngleRotation::Clockwise90);

    ASSERT_TRUE(rotated.has_value());
    ASSERT_EQ(QSize(2, 3), rotated->size());
    EXPECT_EQ(source.pixelColor(0, 1), rotated->pixelColor(0, 0));
    EXPECT_EQ(source.pixelColor(0, 0), rotated->pixelColor(1, 0));
    EXPECT_EQ(source.pixelColor(2, 1), rotated->pixelColor(0, 2));
    EXPECT_EQ(source.pixelColor(2, 0), rotated->pixelColor(1, 2));
}

}  // namespace
}  // namespace flexraw::core::geometry
