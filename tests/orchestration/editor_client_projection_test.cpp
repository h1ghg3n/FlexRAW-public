#include <array>
#include <utility>

#include <gtest/gtest.h>

#include "editor_client_projection.h"

namespace flexraw::core::orchestration
{
namespace
{

TEST(EditorClientProjectionTest, PreservesEveryHslChannelAcrossClientBoundary)
{
    types::DevelopParams params;
    for (std::size_t index = 0; index < params.hsl.channels.size(); ++index)
    {
        const float value = static_cast<float>(index + 1) / 8.0F;
        params.hsl.channels[index] = {value, -value, value * 0.5F};
    }
    const auto snapshot = toClientDevelopParams(params);
    EXPECT_EQ(snapshot.hsl, params.hsl);
    EXPECT_EQ(fromClientDevelopParams(snapshot), params);
}

TEST(EditorClientProjectionTest, PreservesGeometryRecipeAcrossClientBoundary)
{
    types::DevelopParams params;
    params.rightAngleRotation = types::RightAngleRotation::Rotate180;
    params.crop = {0.1, 0.2, 0.8, 0.9};

    const client::EditorDevelopParams snapshot = toClientDevelopParams(params);

    EXPECT_EQ(params.rightAngleRotation, snapshot.rightAngleRotation);
    EXPECT_EQ(params.crop, snapshot.crop);
    EXPECT_EQ(params, fromClientDevelopParams(snapshot));
}

TEST(EditorClientProjectionTest, RoundTripsEverySourceBindingState)
{
    constexpr std::array mappings{
        std::pair{catalog::SourceBindingState::FingerprintPending, client::CatalogSourceState::FingerprintPending},
        std::pair{catalog::SourceBindingState::Available, client::CatalogSourceState::Available},
        std::pair{catalog::SourceBindingState::Missing, client::CatalogSourceState::Missing},
        std::pair{catalog::SourceBindingState::VerificationRequired, client::CatalogSourceState::VerificationRequired},
        std::pair{catalog::SourceBindingState::IdentityUnverified, client::CatalogSourceState::IdentityUnverified},
        std::pair{catalog::SourceBindingState::ReplacementDetected, client::CatalogSourceState::ReplacementDetected},
        std::pair{catalog::SourceBindingState::Unreadable, client::CatalogSourceState::Unreadable},
        std::pair{catalog::SourceBindingState::Unlinked, client::CatalogSourceState::Unlinked},
    };

    for (const auto& [domainState, clientState] : mappings)
    {
        EditorState state;
        state.sourceState = domainState;

        const client::EditorSnapshot projected = toClientEditorSnapshot(state, false);
        const EditorState restored = fromClientEditorSnapshot(projected);

        ASSERT_TRUE(projected.sourceState.has_value());
        EXPECT_EQ(clientState, *projected.sourceState);
        ASSERT_TRUE(restored.sourceState.has_value());
        EXPECT_EQ(domainState, *restored.sourceState);
    }
}

}  // namespace
}  // namespace flexraw::core::orchestration
