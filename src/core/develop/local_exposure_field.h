#pragma once

#include <span>

#include "local_mask.h"
#include "pixel_geometry.h"

namespace flexraw::core::develop
{

// Geometry는 source orientation/user rotation 후, crop 전 canonical full frame 좌표입니다.
// ID·enabled·fingerprint·Editor 상태는 caller가 검증/투영하고 계산에 전달하지 않습니다.
struct LocalExposureAdjustment
{
    types::LocalMaskGeometry geometry;
    float exposureEv{0.0F};
};

// Synchronous 호출 동안만 빌립니다. LM-3A는 RGBA8 raster와 region의 1:1 대응만 허용합니다.
struct LocalExposureFieldView
{
    std::span<const LocalExposureAdjustment> adjustments;
    types::PixelSize canonicalFullGeometry;
    types::PixelRect region;
};

// Canonical region은 halo를 제외한 output의 exact pixel edges입니다.
// Input sample은 R.origin + (index - O.origin + 0.5) * R.extent / S.extent입니다.
// Output은 native 또는 축소이며 outputInInput의 extent는 outputSize와 같습니다.
struct LocalExposureSamplingGrid
{
    types::PixelRect canonicalRegion;
    types::PixelSize outputSize;
    types::PixelRect outputInInput;
};

// Source pixels와 adjustment는 synchronous 호출 동안만 빌립니다.
// Halo도 같은 sampling phase를 사용하며 input sample을 source 밖으로 clamp하지 않습니다.
struct LocalExposureGridFieldView
{
    std::span<const LocalExposureAdjustment> adjustments;
    types::PixelSize canonicalFullGeometry;
    LocalExposureSamplingGrid grid;
};

}  // namespace flexraw::core::develop
