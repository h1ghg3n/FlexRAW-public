#include <optional>
#include <utility>

#include "geometry_processing.h"
#include "owned_rgba8_image.h"
#include "portable_png_processing.h"

namespace flexraw::core::render
{
namespace
{

// 목적: pipeline stage와 module failure를 결합한 실패 결과 생성
// 입력: stage: 실패한 처리 단계, cause: module 또는 allocation 오류
// 출력: stage identity를 보존한 render 실패
template<typename Cause>
[[nodiscard]] PortablePngProcessingResult makeFailure(const PortablePngProcessingStage stage, Cause cause)
{
    return PortablePngProcessingResult::failure(PortablePngProcessingError{stage, std::move(cause)});
}

// 목적: source geometry와 같은 tight RGBA8 destination allocation
// 입력: source: geometry를 제공할 current processing owner
// 출력: allocated owner 또는 geometry allocation 실패
[[nodiscard]] std::optional<image::OwnedRgba8Image> allocateLike(const image::OwnedRgba8Image& source)
{
    return image::OwnedRgba8Image::allocate(source.width(), source.height());
}

// 목적: neutral Geometry entry를 위한 tight destination을 만들고 source region 적용
// 입력: source: immutable source owner, region: 복사할 pixel rectangle
// 출력: cropped owner 또는 allocation/geometry failure
[[nodiscard]] types::Result<image::OwnedRgba8Image, geometry::GeometryProcessingError> applyOwnedGeometry(
    const image::OwnedRgba8Image& source, const geometry::PixelRect& region)
{
    std::optional<image::OwnedRgba8Image> output = image::OwnedRgba8Image::allocate(region.width, region.height);
    if (!output.has_value())
    {
        return types::Result<image::OwnedRgba8Image, geometry::GeometryProcessingError>::failure(
            {geometry::GeometryProcessingErrorCode::UnsupportedGeometry});
    }
    const geometry::GeometryProcessingResult applied =
        geometry::applyGeometry(source.constView(), output->mutableView(), region);
    if (applied.hasError())
    {
        return types::Result<image::OwnedRgba8Image, geometry::GeometryProcessingError>::failure(applied.error());
    }
    return types::Result<image::OwnedRgba8Image, geometry::GeometryProcessingError>::success(std::move(*output));
}

// 목적: neutral right-angle rotation 결과를 소유할 image를 만들고 pixel projection 실행
// 입력: source: source orientation 적용 후 owner, rotation: 적용할 user rotation
// 출력: rotated owner 또는 allocation/geometry failure
[[nodiscard]] types::Result<image::OwnedRgba8Image, geometry::GeometryProcessingError> applyOwnedRightAngleRotation(
    const image::OwnedRgba8Image& source, const types::RightAngleRotation rotation)
{
    const geometry::GeometrySizeResult outputSize =
        geometry::resolveRightAngleOutputSize(source.width(), source.height(), rotation);
    if (outputSize.hasError())
    {
        return types::Result<image::OwnedRgba8Image, geometry::GeometryProcessingError>::failure(outputSize.error());
    }
    std::optional<image::OwnedRgba8Image> output =
        image::OwnedRgba8Image::allocate(outputSize.value().width, outputSize.value().height);
    if (!output.has_value())
    {
        return types::Result<image::OwnedRgba8Image, geometry::GeometryProcessingError>::failure(
            {geometry::GeometryProcessingErrorCode::UnsupportedGeometry});
    }
    const geometry::GeometryProcessingResult applied =
        geometry::applyRightAngleRotation(source.constView(), output->mutableView(), rotation);
    if (applied.hasError())
    {
        return types::Result<image::OwnedRgba8Image, geometry::GeometryProcessingError>::failure(applied.error());
    }
    return types::Result<image::OwnedRgba8Image, geometry::GeometryProcessingError>::success(std::move(*output));
}

}  // namespace

PortablePngProcessingResult processRawToPng(const PortablePngProcessingRequest& request)
{
    raw::RawDecodeResult decoded = raw::decodeRawRaster8(request.inputPath);
    if (decoded.hasError())
    {
        return makeFailure(PortablePngProcessingStage::Decode, decoded.error());
    }

    raw::RawRgba8BridgeResult bridged = raw::consumeRawRasterToRgba8(std::move(decoded.value()));
    if (bridged.hasError())
    {
        return makeFailure(PortablePngProcessingStage::SourceBridge, bridged.error());
    }
    image::OwnedRgba8Image current = std::move(bridged.value());

    if (request.developParams.rightAngleRotation != types::RightAngleRotation::None)
    {
        auto rotated = applyOwnedRightAngleRotation(current, request.developParams.rightAngleRotation);
        if (rotated.hasError())
        {
            return makeFailure(PortablePngProcessingStage::Develop, rotated.error());
        }
        current = std::move(rotated.value());
    }

    const geometry::GeometryPlanResult geometryPlan =
        geometry::resolveGeometryPlan(current.width(),
                                      current.height(),
                                      request.developParams.crop,
                                      develop::requiredDevelopInputHalo(request.developParams));
    if (geometryPlan.hasError())
    {
        return makeFailure(PortablePngProcessingStage::Develop, geometryPlan.error());
    }
    if (!geometry::isFullRegion(current.width(), current.height(), geometryPlan.value().developRegion))
    {
        auto croppedSource = applyOwnedGeometry(current, geometryPlan.value().developRegion);
        if (croppedSource.hasError())
        {
            return makeFailure(PortablePngProcessingStage::Develop, croppedSource.error());
        }
        current = std::move(croppedSource.value());
    }

    std::optional<image::OwnedRgba8Image> developed = allocateLike(current);
    if (!developed.has_value())
    {
        return makeFailure(PortablePngProcessingStage::Develop,
                           PortablePngProcessingInternalErrorCode::ImageAllocationFailed);
    }
    const develop::DevelopProcessingResult developResult =
        develop::applyDevelop(current.constView(), developed->mutableView(), request.developParams, 1);
    if (developResult.hasError())
    {
        return makeFailure(PortablePngProcessingStage::Develop, developResult.error());
    }
    current = std::move(*developed);

    if (!geometry::isFullRegion(current.width(), current.height(), geometryPlan.value().outputRegion))
    {
        auto croppedOutput = applyOwnedGeometry(current, geometryPlan.value().outputRegion);
        if (croppedOutput.hasError())
        {
            return makeFailure(PortablePngProcessingStage::Develop, croppedOutput.error());
        }
        current = std::move(croppedOutput.value());
    }

    color::IccProfileDataResult srgbProfile = color::createSrgbIccProfileData();
    if (srgbProfile.hasError())
    {
        return makeFailure(PortablePngProcessingStage::Color, srgbProfile.error());
    }
    std::optional<image::OwnedRgba8Image> colorOutput = allocateLike(current);
    if (!colorOutput.has_value())
    {
        return makeFailure(PortablePngProcessingStage::Color,
                           PortablePngProcessingInternalErrorCode::ImageAllocationFailed);
    }
    const color::ColorProcessingResult colorResult = color::transformIccRgba8(
        current.constView(), colorOutput->mutableView(), srgbProfile.value(), srgbProfile.value());
    if (colorResult.hasError())
    {
        return makeFailure(PortablePngProcessingStage::Color, colorResult.error());
    }
    current = std::move(*colorOutput);

    export_::PngEncodingResult encoded = export_::encodePng8Srgb(current.constView());
    if (encoded.hasError())
    {
        return makeFailure(PortablePngProcessingStage::Encode, encoded.error());
    }

    return PortablePngProcessingResult::success(std::move(encoded.value()));
}

}  // namespace flexraw::core::render
