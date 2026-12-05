#pragma once

#include <cstdint>
#include <filesystem>
#include <variant>

#include "color_processing.h"
#include "develop_params.h"
#include "develop_processing.h"
#include "geometry_processing.h"
#include "png_encoder.h"
#include "raw_processing.h"
#include "raw_rgba8_bridge.h"
#include "result.h"

namespace flexraw::core::render
{

enum class PortablePngProcessingStage : std::uint8_t
{
    Decode,
    SourceBridge,
    Develop,
    Color,
    Encode,
};

enum class PortablePngProcessingInternalErrorCode : std::uint8_t
{
    ImageAllocationFailed,
};

using PortablePngProcessingCause = std::variant<PortablePngProcessingInternalErrorCode,
                                                raw::RawDecodeError,
                                                raw::RawRgba8BridgeError,
                                                geometry::GeometryProcessingError,
                                                develop::DevelopProcessingError,
                                                color::ColorProcessingError,
                                                export_::PngEncodingError>;

struct PortablePngProcessingError
{
    PortablePngProcessingStage stage{PortablePngProcessingStage::Decode};
    PortablePngProcessingCause cause{PortablePngProcessingInternalErrorCode::ImageAllocationFailed};
};

struct PortablePngProcessingRequest
{
    std::filesystem::path inputPath;
    types::DevelopParams developParams;
};

using PortablePngProcessingResult = types::Result<export_::EncodedPng8, PortablePngProcessingError>;

// 목적: resolved RAW를 기존 Geometry/Develop/Color 순서로 처리해 PNG8/sRGB owner 반환
// 입력: request: 실행 기기에서 읽을 수 있는 source path와 neutral Develop recipe
// 출력: final destination과 독립적인 encoded owner 또는 계산 stage/cause; 메모리 부족은 예외
[[nodiscard]] PortablePngProcessingResult processRawToPng(const PortablePngProcessingRequest& request);

}  // namespace flexraw::core::render
