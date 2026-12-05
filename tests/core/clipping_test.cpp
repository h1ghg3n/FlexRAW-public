#include <QColor>
#include <QImage>

#include <gtest/gtest.h>

#include "clipping.h"

namespace flexraw::core::develop
{
namespace
{

TEST(Clipping, CountsShadowAndAnyChannelHighlightPixels)
{
    QImage image(QSize(4, 1), QImage::Format_RGBA8888);
    image.setPixelColor(0, 0, QColor(2, 1, 0, 255));
    image.setPixelColor(1, 0, QColor(253, 30, 20, 255));
    image.setPixelColor(2, 0, QColor(10, 10, 10, 255));
    image.setPixelColor(3, 0, QColor(250, 252, 252, 255));

    const ClippingSummaryResult result = calculateClippingSummary(image);

    ASSERT_TRUE(result.hasValue());
    EXPECT_EQ(4U, result.value().pixelCount);
    EXPECT_EQ(1U, result.value().shadowPixelCount);
    EXPECT_EQ(1U, result.value().highlightPixelCount);
    EXPECT_EQ(0U, result.value().nearShadowPixelCount);
    EXPECT_EQ(1U, result.value().nearHighlightPixelCount);
}

TEST(Clipping, CountsExclusiveNearClippingAtBoundaries)
{
    QImage image(QSize(8, 1), QImage::Format_RGBA8888);
    image.setPixelColor(0, 0, QColor(2, 2, 2, 255));
    image.setPixelColor(1, 0, QColor(3, 3, 3, 255));
    image.setPixelColor(2, 0, QColor(8, 7, 6, 255));
    image.setPixelColor(3, 0, QColor(9, 0, 0, 255));
    image.setPixelColor(4, 0, QColor(253, 30, 20, 255));
    image.setPixelColor(5, 0, QColor(247, 30, 20, 255));
    image.setPixelColor(6, 0, QColor(30, 252, 20, 255));
    image.setPixelColor(7, 0, QColor(246, 30, 20, 255));

    const ClippingSummaryResult result = calculateClippingSummary(image);

    ASSERT_TRUE(result.hasValue());
    EXPECT_EQ(8U, result.value().pixelCount);
    EXPECT_EQ(1U, result.value().shadowPixelCount);
    EXPECT_EQ(1U, result.value().highlightPixelCount);
    EXPECT_EQ(2U, result.value().nearShadowPixelCount);
    EXPECT_EQ(2U, result.value().nearHighlightPixelCount);
}

TEST(Clipping, ProducesHardPixelMapWithoutChangingSummarySemantics)
{
    QImage image(QSize(5, 1), QImage::Format_RGBA8888);
    image.setPixelColor(0, 0, QColor(2, 1, 0, 255));
    image.setPixelColor(1, 0, QColor(253, 30, 20, 255));
    image.setPixelColor(2, 0, QColor(8, 7, 6, 255));
    image.setPixelColor(3, 0, QColor(247, 30, 20, 255));
    image.setPixelColor(4, 0, QColor(100, 100, 100, 255));

    const ClippingAnalysisResult result = calculateClippingAnalysis(image);

    ASSERT_TRUE(result.hasValue());
    EXPECT_EQ(5U, result.value().summary.pixelCount);
    EXPECT_EQ(1U, result.value().summary.shadowPixelCount);
    EXPECT_EQ(1U, result.value().summary.highlightPixelCount);
    EXPECT_EQ(1U, result.value().summary.nearShadowPixelCount);
    EXPECT_EQ(1U, result.value().summary.nearHighlightPixelCount);
    EXPECT_EQ(5, result.value().hardClippingMap.width);
    EXPECT_EQ(1, result.value().hardClippingMap.height);
    ASSERT_EQ(2U, result.value().hardClippingMap.packedData().size());
    EXPECT_EQ(HardClippingClass::Shadow, result.value().hardClippingMap.classificationAt(0, 0));
    EXPECT_EQ(HardClippingClass::Highlight, result.value().hardClippingMap.classificationAt(1, 0));
    EXPECT_EQ(HardClippingClass::None, result.value().hardClippingMap.classificationAt(2, 0));
    EXPECT_EQ(HardClippingClass::None, result.value().hardClippingMap.classificationAt(3, 0));
    EXPECT_EQ(HardClippingClass::None, result.value().hardClippingMap.classificationAt(4, 0));
    EXPECT_FALSE(result.value().hardClippingMap.classificationAt(5, 0).has_value());
}

TEST(Clipping, RejectsNullImage)
{
    const ClippingSummaryResult result = calculateClippingSummary(QImage{});

    ASSERT_TRUE(result.hasError());
    EXPECT_EQ(types::ErrorCode::InvalidArgument, result.error().code);

    const ClippingAnalysisResult analysis = calculateClippingAnalysis(QImage{});
    ASSERT_TRUE(analysis.hasError());
    EXPECT_EQ(types::ErrorCode::InvalidArgument, analysis.error().code);
}

}  // namespace
}  // namespace flexraw::core::develop
