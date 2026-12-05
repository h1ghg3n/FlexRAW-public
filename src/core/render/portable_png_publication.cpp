#include <utility>

#include "portable_png_render_pipeline.h"

namespace flexraw::core::render
{
namespace
{

// 목적: 계산 단계 identity를 기존 CLI compatibility stage로 투영
// 입력: stage: publication을 포함하지 않는 계산 단계
// 출력: 같은 의미를 가진 기존 render stage
[[nodiscard]] PortablePngRenderStage renderStage(const PortablePngProcessingStage stage) noexcept
{
    switch (stage)
    {
    case PortablePngProcessingStage::Decode:
        return PortablePngRenderStage::Decode;
    case PortablePngProcessingStage::SourceBridge:
        return PortablePngRenderStage::SourceBridge;
    case PortablePngProcessingStage::Develop:
        return PortablePngRenderStage::Develop;
    case PortablePngProcessingStage::Color:
        return PortablePngRenderStage::Color;
    case PortablePngProcessingStage::Encode:
        return PortablePngRenderStage::Encode;
    }
    return PortablePngRenderStage::Decode;
}

}  // namespace

PortablePngRenderResult renderRawToPortablePng(const PortablePngRenderRequest& request)
{
    PortablePngProcessingResult encoded = processRawToPng({request.inputPath, request.developParams});
    if (encoded.hasError())
    {
        const PortablePngProcessingError& error = encoded.error();
        const PortablePngRenderCause cause =
            std::visit([](const auto& value) -> PortablePngRenderCause { return value; }, error.cause);
        return PortablePngRenderResult::failure({renderStage(error.stage), cause});
    }

    export_::PngArtifactPublishResult published =
        export_::publishPngArtifactNoReplace(encoded.value(), request.outputPath);
    if (published.hasError())
    {
        return PortablePngRenderResult::failure({PortablePngRenderStage::Publish, published.error()});
    }
    return PortablePngRenderResult::success(std::move(published.value()));
}

}  // namespace flexraw::core::render
