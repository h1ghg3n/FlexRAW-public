#include <cmath>
#include <limits>

#include <gtest/gtest.h>

#include "develop_recipe.h"
#include "local_mask_document.h"
#include "local_mask_geometry.h"
#include "local_mask_processing.h"

namespace flexraw::core
{
namespace
{

// 목적: validation과 source projection 검증용 neutral document 생성
// 입력: 없음
// 출력: 완전한 fingerprint/basis와 stable mask ID를 가진 한-mask document
[[nodiscard]] types::LocalMaskDocument makeMaskDocument()
{
    types::LocalMaskSourceBasis basis;
    basis.width = 400;
    basis.height = 200;
    basis.sizeBytes = 1234;
    basis.modifiedAtMs = 5678;
    basis.sha256 = std::array<std::uint8_t, 32>{};
    types::LocalExposureMask mask;
    mask.id.bytes[0] = 1;
    return {basis, {mask}};
}

TEST(LocalMaskRecipeTest, KeepsGlobalParametersSeparateAndPreservesDisabledZeroEffectMasks)
{
    types::DevelopRecipe recipe;
    EXPECT_EQ(recipe.params, types::DevelopParams{});
    EXPECT_FALSE(develop::findLocalMaskDocumentValidationIssue(recipe.localMasks).has_value());
    recipe.localMasks = makeMaskDocument();
    recipe.localMasks.masks[0].enabled = false;
    const auto before = recipe;
    EXPECT_FALSE(develop::findLocalMaskDocumentValidationIssue(recipe.localMasks).has_value());
    EXPECT_EQ(recipe, before);
    EXPECT_EQ(recipe.localMasks.masks.size(), 1U);
}

TEST(LocalMaskRecipeTest, RejectsMissingBasisDuplicateIdsAndInvalidDisabledEntries)
{
    auto document = makeMaskDocument();
    document.sourceBasis.reset();
    EXPECT_EQ(develop::findLocalMaskDocumentValidationIssue(document),
              develop::LocalMaskDocumentValidationIssue::InvalidSourceBasis);
    document = makeMaskDocument();
    document.masks.push_back(document.masks[0]);
    EXPECT_EQ(develop::findLocalMaskDocumentValidationIssue(document),
              develop::LocalMaskDocumentValidationIssue::DuplicateMaskId);
    document = makeMaskDocument();
    document.masks[0].id = {};
    EXPECT_EQ(develop::findLocalMaskDocumentValidationIssue(document),
              develop::LocalMaskDocumentValidationIssue::InvalidMaskId);
    document = makeMaskDocument();
    document.masks[0].enabled = false;
    document.masks[0].exposureEv = std::numeric_limits<float>::infinity();
    EXPECT_EQ(develop::findLocalMaskDocumentValidationIssue(document),
              develop::LocalMaskDocumentValidationIssue::InvalidExposure);
    document = makeMaskDocument();
    document.masks.clear();
    EXPECT_EQ(develop::findLocalMaskDocumentValidationIssue(document),
              develop::LocalMaskDocumentValidationIssue::NonCanonicalEmpty);
}

TEST(LocalMaskRecipeTest, RequiresCompleteFingerprintAndValidOrientedSourceGeometry)
{
    auto document = makeMaskDocument();
    document.sourceBasis->sha256.reset();
    EXPECT_TRUE(develop::findLocalMaskDocumentValidationIssue(document).has_value());
    document = makeMaskDocument();
    document.sourceBasis->width = 0;
    EXPECT_TRUE(develop::findLocalMaskDocumentValidationIssue(document).has_value());
    document = makeMaskDocument();
    document.sourceBasis->orientation = 9;
    EXPECT_TRUE(develop::findLocalMaskDocumentValidationIssue(document).has_value());
}

TEST(LocalMaskRecipeTest, ProjectsAndUnprojectsOffCanvasLinearHandlesWithoutMutatingSource)
{
    const types::LocalMaskGeometry source = types::LinearGradientMask{{-0.25, 0.25}, {0.75, 1.25}, true};
    const auto before = source;
    for (const auto rotation : {types::RightAngleRotation::None,
                                types::RightAngleRotation::Clockwise90,
                                types::RightAngleRotation::Rotate180,
                                types::RightAngleRotation::CounterClockwise90})
    {
        const auto projected = geometry::projectLocalMaskGeometry(source, 400, 200, rotation);
        ASSERT_TRUE(projected.hasValue());
        const auto restored = geometry::unprojectLocalMaskGeometry(projected.value(), 400, 200, rotation);
        ASSERT_TRUE(restored.hasValue());
        EXPECT_EQ(restored.value(), source);
    }
    EXPECT_EQ(source, before);
}

TEST(LocalMaskRecipeTest, ProjectsEllipseWithPhysicalRadiiAndEquivalentCoverage)
{
    const types::LocalMaskGeometry source = types::RadialGradientMask{{0.5, 0.5}, 0.25, 0.1};
    const auto projected = geometry::projectLocalMaskGeometry(source, 400, 200, types::RightAngleRotation::Clockwise90);
    ASSERT_TRUE(projected.hasValue());
    const auto& canonical = std::get<types::RadialGradientMask>(projected.value());
    EXPECT_DOUBLE_EQ(canonical.radiusX, 0.5);
    EXPECT_DOUBLE_EQ(canonical.radiusY, 0.05);
    const auto originalCoverage =
        develop::calculateLocalMaskCoverage(std::get<types::RadialGradientMask>(source), {400, 200, 250.0, 100.0});
    const auto rotatedCoverage = develop::calculateLocalMaskCoverage(canonical, {200, 400, 100.0, 250.0});
    ASSERT_TRUE(originalCoverage.hasValue());
    ASSERT_TRUE(rotatedCoverage.hasValue());
    EXPECT_NEAR(originalCoverage.value(), rotatedCoverage.value(), 1e-12);
    const auto restored =
        geometry::unprojectLocalMaskGeometry(projected.value(), 400, 200, types::RightAngleRotation::Clockwise90);
    ASSERT_TRUE(restored.hasValue());
    EXPECT_NEAR(std::get<types::RadialGradientMask>(restored.value()).radiusX, 0.25, 1e-12);
    EXPECT_NEAR(std::get<types::RadialGradientMask>(restored.value()).rotationRadians, 0.0, 1e-12);
}

TEST(LocalMaskRecipeTest, RejectsInvalidProjectionInputsBeforeReturningGeometry)
{
    const types::LocalMaskGeometry source = types::LinearGradientMask{};
    EXPECT_TRUE(geometry::projectLocalMaskGeometry(source, 0, 200, types::RightAngleRotation::None).hasError());
    EXPECT_TRUE(
        geometry::projectLocalMaskGeometry(source, 400, 200, static_cast<types::RightAngleRotation>(255)).hasError());
    const types::LocalMaskGeometry invalid = types::RadialGradientMask{{0.5, 0.5}, 0.0, 0.1};
    EXPECT_TRUE(geometry::projectLocalMaskGeometry(invalid, 400, 200, types::RightAngleRotation::None).hasError());
}

}  // namespace
}  // namespace flexraw::core
