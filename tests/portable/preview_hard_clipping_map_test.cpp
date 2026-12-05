#include <cstdint>
#include <vector>

#include <gtest/gtest.h>

#include "preview_hard_clipping_map.h"

namespace flexraw::core::client
{
namespace
{

TEST(PreviewHardClippingMapTest, PreservesPackedHardPixelClasses)
{
    const std::optional<PreviewHardClippingMap> map = PreviewHardClippingMap::create(3, 2, {0x24, 0x06});

    ASSERT_TRUE(map.has_value());
    EXPECT_EQ(3U, map->width());
    EXPECT_EQ(2U, map->height());
    EXPECT_EQ(PreviewHardClippingClass::None, map->classificationAt(0, 0));
    EXPECT_EQ(PreviewHardClippingClass::Shadow, map->classificationAt(1, 0));
    EXPECT_EQ(PreviewHardClippingClass::Highlight, map->classificationAt(2, 0));
    EXPECT_EQ(PreviewHardClippingClass::None, map->classificationAt(0, 1));
    EXPECT_EQ(PreviewHardClippingClass::Highlight, map->classificationAt(1, 1));
    EXPECT_EQ(PreviewHardClippingClass::Shadow, map->classificationAt(2, 1));
    EXPECT_FALSE(map->classificationAt(3, 0).has_value());
}

TEST(PreviewHardClippingMapTest, RejectsInvalidGeometryCodesAndTrailingBits)
{
    EXPECT_FALSE(PreviewHardClippingMap::create(0, 1, {}).has_value());
    EXPECT_FALSE(PreviewHardClippingMap::create(4, 1, {}).has_value());
    EXPECT_FALSE(PreviewHardClippingMap::create(1, 1, {0x03}).has_value());
    EXPECT_FALSE(PreviewHardClippingMap::create(1, 1, {0x04}).has_value());
}

}  // namespace
}  // namespace flexraw::core::client
