#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

#include "develop_params.h"

namespace flexraw::core::develop::test
{

struct GlobalDevelopCase
{
    std::string_view name;
    types::DevelopParams params;
};

// 목적: migration 이전과 이후에 동일한 global stage matrix 생성
// 입력: 없음
// 출력: no-op, point/HSL, 개별 spatial과 전체 chain의 고정 parameter
inline std::array<GlobalDevelopCase, 8> globalDevelopCases()
{
    std::array<GlobalDevelopCase, 8> cases;
    cases[0].name = "noop";
    cases[1].name = "point";
    auto& point = cases[1].params;
    point.exposureEv = 0.35F;
    point.contrast = 0.2F;
    point.highlights = -0.25F;
    point.shadows = 0.25F;
    point.whites = 0.1F;
    point.blacks = -0.1F;
    point.saturation = 0.1F;
    point.vibrance = 0.2F;
    point.dehaze = 0.1F;
    point.whiteBalanceMode = types::WhiteBalanceMode::Custom;
    point.whiteBalanceTemperatureKelvin = 6200.0F;
    point.whiteBalanceTint = 0.05F;
    point.toneCurveShadows = -0.05F;
    point.toneCurveLights = 0.05F;
    point.pointCurveBlack = 0.02F;
    point.pointCurveMidtones = -0.03F;
    cases[2].name = "hsl";
    cases[2].params.hsl.channels[0] = {0.2F, -0.3F, 0.1F};
    cases[2].params.hsl.channels[4] = {-0.25F, 0.2F, -0.15F};
    cases[3].name = "nr";
    cases[3].params.luminanceNoiseReduction = 0.15F;
    cases[3].params.colorNoiseReduction = 0.2F;
    cases[4].name = "clarity";
    cases[4].params.clarity = 0.25F;
    cases[5].name = "sharpen";
    cases[5].params.sharpeningAmount = 0.3F;
    cases[5].params.sharpeningRadius = 1.2F;
    cases[5].params.sharpeningDetail = 0.2F;
    cases[5].params.sharpeningMasking = 0.1F;
    cases[6].name = "full-chain";
    cases[6].params = point;
    cases[6].params.hsl = cases[2].params.hsl;
    cases[6].params.luminanceNoiseReduction = 0.15F;
    cases[6].params.colorNoiseReduction = 0.2F;
    cases[6].params.clarity = 0.15F;
    cases[6].params.sharpeningAmount = 0.25F;
    cases[6].params.sharpeningRadius = 1.2F;
    cases[6].params.sharpeningDetail = 0.2F;
    cases[6].params.sharpeningMasking = 0.1F;
    cases[7] = {"full-chain-radius-one", cases[6].params};
    cases[7].params.sharpeningRadius = 1.0F;
    return cases;
}

// 목적: alpha/stride 경계를 포함하는 deterministic RGBA8 source 생성
// 입력: caller-owned bytes와 logical geometry/stride
// 출력: logical pixel만 갱신하며 padding은 유지
inline void fillDevelopSource(std::span<std::uint8_t> bytes,
                              std::uint32_t width,
                              std::uint32_t height,
                              std::size_t stride)
{
    for (std::uint32_t row = 0; row < height; ++row)
    {
        for (std::uint32_t column = 0; column < width; ++column)
        {
            const auto offset = row * stride + column * 4;
            bytes[offset] = static_cast<std::uint8_t>((column * 37 + row * 19) % 256);
            bytes[offset + 1] = static_cast<std::uint8_t>((column * 11 + row * 53 + 71) % 256);
            bytes[offset + 2] = static_cast<std::uint8_t>((column * 67 + row * 7 + 29) % 256);
            bytes[offset + 3] = static_cast<std::uint8_t>((column * 13 + row * 31) % 256);
        }
    }
}

}  // namespace flexraw::core::develop::test
