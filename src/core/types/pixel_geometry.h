#pragma once

#include <cstdint>

namespace flexraw::core::types
{

struct PixelRect
{
    std::uint32_t x{0};
    std::uint32_t y{0};
    std::uint32_t width{0};
    std::uint32_t height{0};

    bool operator==(const PixelRect&) const = default;
};

struct PixelSize
{
    std::uint32_t width{0};
    std::uint32_t height{0};

    bool operator==(const PixelSize&) const = default;
};

}  // namespace flexraw::core::types
