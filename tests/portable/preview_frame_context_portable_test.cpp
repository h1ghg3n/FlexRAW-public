#include <limits>

#include <gtest/gtest.h>

#include "preview_presentation_client.h"

namespace flexraw::core::client
{
namespace
{

TEST(PreviewFrameContextTest, ValidatesCanonicalBoundsWithoutOverflowOrMissingIdentity)
{
    PreviewFrameProjection projection{1, {8191, 5463}, {8190, 5462, 1, 1}};
    EXPECT_TRUE(isValidPreviewFrameProjection(projection));
    projection.canonicalRegion.width = 2;
    EXPECT_FALSE(isValidPreviewFrameProjection(projection));
    projection.canonicalRegion = {1, 1, std::numeric_limits<std::uint32_t>::max(), 1};
    EXPECT_FALSE(isValidPreviewFrameProjection(projection));
    projection.canonicalRegion = {0, 0, 8191, 5463};
    projection.projectionId = 0;
    EXPECT_FALSE(isValidPreviewFrameProjection(projection));
}

TEST(PreviewFrameContextTest, ExactParentRetainsIndependentContentDraftRoleAndSequence)
{
    PreviewExactDetailParent parent{
        {{7}, {3}, {5}, {{11}, {13}}, PreviewDraftIdentity{17, 0}, PreviewFrameRole::EditableTool, {19}},
        {23, {640, 480}, {0, 0, 640, 480}}};
    EXPECT_TRUE(isValidPreviewExactDetailParent(parent));
    const auto captured = parent;
    parent.context.contentRevision.localMasks.value++;
    EXPECT_NE(parent, captured);
    parent = captured;
    parent.context.draftIdentity->draftRevision++;
    EXPECT_NE(parent, captured);
    parent = captured;
    parent.context.role = PreviewFrameRole::Before;
    EXPECT_FALSE(isValidPreviewExactDetailParent(parent));
    parent.context.role = PreviewFrameRole::Detail;
    EXPECT_FALSE(isValidPreviewExactDetailParent(parent));
    parent.context.role = PreviewFrameRole::Normal;
    EXPECT_TRUE(isValidPreviewExactDetailParent(parent));
    parent.context.sourceBindingToken.value = 0;
    EXPECT_FALSE(isValidPreviewExactDetailParent(parent));
}

TEST(PreviewFrameContextTest, LegacySnapshotsDoNotInventExactProjectionOrParent)
{
    const auto pixels = DisplayFrame::create(1, 1, 4, 1, {1, 2, 3, 255});
    ASSERT_TRUE(pixels);
    PreviewFrameSnapshot frame{{}, {}, {}, {}, PreviewFrameTier::Thumbnail, PreviewPresentationMode::Final, *pixels};
    PreviewDetailFrameSnapshot detail{{}, {}, {}, {}, {}, {}, *pixels};
    SetPreviewDetailCommand command{true, {7}, {1, 2, 3, 4}};
    EXPECT_FALSE(frame.frameProjection);
    EXPECT_FALSE(frame.capturedContext);
    EXPECT_FALSE(detail.exactParent);
    EXPECT_FALSE(command.exactParent);
    EXPECT_EQ(command.sourceFrameRequestId.value, 7U);
    EXPECT_EQ(command.region, (PreviewSourceRegion{1, 2, 3, 4}));
}

}  // namespace
}  // namespace flexraw::core::client
