#include "raw_processing.h"

namespace flexraw::core::raw
{

// 목적: Preview와 Export가 source flip과 pending orientation을 같은 규칙으로 해석
// 입력: validated decoded raster의 immutable observation
// 출력: orientation 적용 후 full geometry 또는 증명할 수 없으면 빈 값
std::optional<RawSourceGeometry> resolveRawSourceGeometry(const RawDecodedRaster8& raster) noexcept
{
    std::uint8_t orientation = 0;
    const int flip = raster.observation().sourceFlip;
    switch (flip)
    {
    case 0:
        orientation = 1;
        break;
    case 3:
    case 180:
        orientation = 3;
        break;
    case 5:
    case 270:
        orientation = 8;
        break;
    case 6:
    case 90:
        orientation = 6;
        break;
    default:
        return std::nullopt;
    }
    const auto pending = raster.pendingOrientation();
    if (pending != RawOrientation::AsDecoded && pending != rawOrientationFromSourceFlip(flip))
    {
        return std::nullopt;
    }
    const bool quarter =
        pending == RawOrientation::Rotate90Clockwise || pending == RawOrientation::Rotate90CounterClockwise;
    return RawSourceGeometry{
        quarter ? raster.height() : raster.width(), quarter ? raster.width() : raster.height(), orientation};
}

}  // namespace flexraw::core::raw
