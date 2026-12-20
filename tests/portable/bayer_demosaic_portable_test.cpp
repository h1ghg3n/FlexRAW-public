#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "bayer_demosaic.h"
#include "raw_processing.h"

namespace flexraw::core::raw
{
namespace
{

using Rgb = std::array<double, 3>;
using Scene = Rgb (*)(double x, double y);

constexpr BayerChannel R = BayerChannel::Red;
constexpr BayerChannel G = BayerChannel::Green;
constexpr BayerChannel B = BayerChannel::Blue;

const std::array<BayerPattern, 4> AllPatterns{
    BayerPattern{{{{R, G}, {G, B}}}},
    BayerPattern{{{{B, G}, {G, R}}}},
    BayerPattern{{{{G, R}, {B, G}}}},
    BayerPattern{{{{G, B}, {R, G}}}},
};

struct Image
{
    int width{0};
    int height{0};
    std::unique_ptr<std::uint16_t[][4]> pixels;
};

// 목적: 지정 위치에 기록되는 color channel 반환
// 입력: pattern: 2x2 배치, x/y: image 좌표
// 출력: 0(red), 1(green), 2(blue)
[[nodiscard]] std::size_t recordedChannel(const BayerPattern& pattern, const int x, const int y)
{
    return static_cast<std::size_t>(pattern.channels[y % 2][x % 2]);
}

// 목적: scene을 pixel 면적으로 평균한 linear 16-bit 정답 생성
// 입력: scene: 0~1 linear RGB 함수, width/height: image 크기
// 출력: 세 color가 모두 있는 image
[[nodiscard]] Image renderTruth(const Scene scene, const int width, const int height)
{
    constexpr int Samples = 4;
    Image image{width, height, std::make_unique<std::uint16_t[][4]>(static_cast<std::size_t>(width) * height)};
    for (int y = 0; y < height; ++y)
    {
        for (int x = 0; x < width; ++x)
        {
            Rgb sum{};
            for (int sample = 0; sample < Samples * Samples; ++sample)
            {
                const Rgb value = scene(x + (sample % Samples + 0.5) / Samples, y + (sample / Samples + 0.5) / Samples);
                for (std::size_t channel = 0; channel < 3; ++channel)
                {
                    sum[channel] += value[channel] / (Samples * Samples);
                }
            }
            for (std::size_t channel = 0; channel < 3; ++channel)
            {
                image.pixels[static_cast<std::size_t>(y) * width + x][channel] =
                    static_cast<std::uint16_t>(std::lround(60000.0 * sum[channel]));
            }
        }
    }
    return image;
}

// 목적: 정답에서 sensor가 기록할 값만 남긴 뒤 demosaic 실행
// 입력: truth: 세 color 정답, pattern: 기록 배치
// 출력: 복원한 image
[[nodiscard]] Image reconstruct(const Image& truth, const BayerPattern& pattern)
{
    const std::size_t count = static_cast<std::size_t>(truth.width) * truth.height;
    Image image{truth.width, truth.height, std::make_unique<std::uint16_t[][4]>(count)};
    for (int y = 0; y < truth.height; ++y)
    {
        for (int x = 0; x < truth.width; ++x)
        {
            const std::size_t index = static_cast<std::size_t>(y) * truth.width + x;
            const std::size_t channel = recordedChannel(pattern, x, y);
            image.pixels[index][channel] = truth.pixels[index][channel];
        }
    }
    demosaicBayer(image.pixels.get(), image.width, image.height, pattern);
    return image;
}

// 목적: 표시 밝기에 가까운 gamma에서 두 image의 PSNR 계산
// 입력: truth/actual: 같은 크기의 linear image
// 출력: 세 color 전체 PSNR(dB)
[[nodiscard]] double gammaPsnr(const Image& truth, const Image& actual)
{
    const std::size_t count = static_cast<std::size_t>(truth.width) * truth.height;
    double squared = 0.0;
    for (std::size_t index = 0; index < count; ++index)
    {
        for (std::size_t channel = 0; channel < 3; ++channel)
        {
            const double difference = std::pow(truth.pixels[index][channel] / 60000.0, 1.0 / 2.2) -
                                      std::pow(actual.pixels[index][channel] / 60000.0, 1.0 / 2.2);
            squared += difference * difference;
        }
    }
    return -10.0 * std::log10(squared / static_cast<double>(count * 3));
}

// 목적: 중심에서 바깥으로 촘촘해지는 무채색 동심원
// 입력: x/y: image 좌표
// 출력: 세 color가 같은 linear RGB
[[nodiscard]] Rgb neutralZonePlate(const double x, const double y)
{
    const double radius2 = (x - 120.0) * (x - 120.0) + (y - 100.0) * (y - 100.0);
    const double value = 0.45 + 0.35 * std::cos(radius2 * 0.0075);
    return {value, value, value};
}

// 목적: 파란 배경 앞의 밝고 가는 사선
// 입력: x/y: image 좌표
// 출력: linear RGB
[[nodiscard]] Rgb paleTwigsOnSky(const double x, const double y)
{
    const bool falling = std::fabs(std::remainder(0.83 * x + 0.56 * y, 23.0)) < 1.1;
    const bool rising = std::fabs(std::remainder(0.35 * x - 0.94 * y, 31.0)) < 1.4;
    return falling || rising ? Rgb{0.55, 0.44, 0.30} : Rgb{0.06, 0.18, 0.46};
}

// 목적: 색과 밝기가 함께 바뀌는 큰 경계
// 입력: x/y: image 좌표
// 출력: linear RGB
[[nodiscard]] Rgb colourDiscs(const double x, const double y)
{
    const double dx = std::remainder(x, 60.0);
    const double dy = std::remainder(y, 52.0);
    return dx * dx + dy * dy < 360.0 ? Rgb{0.62, 0.20, 0.10} : Rgb{0.22, 0.34, 0.20};
}

struct DngPattern
{
    int size{2};
    std::vector<std::uint8_t> channels;
};

// 목적: LibRaw가 여는 최소 16-bit uncompressed CFA DNG 기록
// 입력: path: 출력 경로, image: sensor 값으로 사용할 무채색 image, pattern: CFA 반복 단위
// 출력: 파일 생성 성공 여부
[[nodiscard]] bool writeNeutralDng(const std::filesystem::path& path, const Image& image, const DngPattern& pattern)
{
    struct Entry
    {
        std::uint16_t tag;
        std::uint16_t type;
        std::uint32_t count;
        std::vector<std::uint8_t> data;
    };
    const auto little = [](const std::vector<std::uint32_t>& values, const std::size_t bytes) {
        std::vector<std::uint8_t> result;
        for (const std::uint32_t value : values)
        {
            for (std::size_t byte = 0; byte < bytes; ++byte)
            {
                result.push_back(static_cast<std::uint8_t>(value >> (8U * byte)));
            }
        }
        return result;
    };
    const std::string model = "Flexraw Test";
    std::vector<std::uint8_t> modelBytes(model.begin(), model.end());
    modelBytes.push_back(0);
    // XYZ(D65)에서 linear sRGB로 가는 행렬이므로 무채색 sensor 값은 출력에서도 무채색이다.
    std::vector<std::uint32_t> matrix;
    for (const int value : {32405, -15371, -4985, -9693, 18760, 416, 556, -2040, 10572})
    {
        matrix.push_back(static_cast<std::uint32_t>(value));
        matrix.push_back(10000U);
    }
    const auto width = static_cast<std::uint32_t>(image.width);
    const auto height = static_cast<std::uint32_t>(image.height);
    const auto repeat = static_cast<std::uint32_t>(pattern.size);
    const std::uint32_t pixelBytes = width * height * 2U;
    const std::vector<Entry> entries{
        {254, 4, 1, little({0}, 4)},
        {256, 4, 1, little({width}, 4)},
        {257, 4, 1, little({height}, 4)},
        {258, 3, 1, little({16}, 2)},
        {259, 3, 1, little({1}, 2)},
        {262, 3, 1, little({32803}, 2)},
        {271, 2, static_cast<std::uint32_t>(modelBytes.size()), modelBytes},
        {272, 2, static_cast<std::uint32_t>(modelBytes.size()), modelBytes},
        {273, 4, 1, {}},
        {277, 3, 1, little({1}, 2)},
        {278, 4, 1, little({height}, 4)},
        {279, 4, 1, little({pixelBytes}, 4)},
        {33421, 3, 2, little({repeat, repeat}, 2)},
        {33422, 1, repeat * repeat, pattern.channels},
        {50706, 1, 4, {1, 4, 0, 0}},
        {50708, 2, static_cast<std::uint32_t>(modelBytes.size()), modelBytes},
        {50717, 4, 1, little({65535}, 4)},
        {50721, 10, 9, little(matrix, 4)},
        {50728, 5, 3, little({1, 1, 1, 1, 1, 1}, 4)},
        {50778, 3, 1, little({21}, 2)},
    };

    const std::uint32_t directoryOffset = 8U;
    std::uint32_t extraOffset = directoryOffset + 2U + 12U * static_cast<std::uint32_t>(entries.size()) + 4U;
    std::uint32_t pixelOffset = extraOffset;
    for (const Entry& entry : entries)
    {
        pixelOffset += entry.data.size() > 4U ? static_cast<std::uint32_t>((entry.data.size() + 1U) & ~1U) : 0U;
    }

    std::vector<std::uint8_t> header{'I', 'I', 42, 0};
    const auto append = [&header](const std::vector<std::uint8_t>& bytes) {
        header.insert(header.end(), bytes.begin(), bytes.end());
    };
    append(little({directoryOffset}, 4));
    append(little({static_cast<std::uint32_t>(entries.size())}, 2));
    std::vector<std::uint8_t> extra;
    for (const Entry& entry : entries)
    {
        append(little({entry.tag, entry.type}, 2));
        append(little({entry.count}, 4));
        std::vector<std::uint8_t> value = entry.tag == 273 ? little({pixelOffset}, 4) : entry.data;
        if (value.size() > 4U)
        {
            append(little({extraOffset + static_cast<std::uint32_t>(extra.size())}, 4));
            value.resize((value.size() + 1U) & ~std::size_t{1U});
            extra.insert(extra.end(), value.begin(), value.end());
        }
        else
        {
            value.resize(4U);
            append(value);
        }
    }
    append(little({0}, 4));
    append(extra);

    std::vector<std::uint32_t> samples;
    for (std::size_t index = 0; index < static_cast<std::size_t>(width) * height; ++index)
    {
        samples.push_back(image.pixels[index][1]);
    }
    const std::vector<std::uint8_t> pixels = little(samples, 2);
    std::ofstream output(path, std::ios::binary);
    output.write(reinterpret_cast<const char*>(header.data()), static_cast<std::streamsize>(header.size()));
    output.write(reinterpret_cast<const char*>(pixels.data()), static_cast<std::streamsize>(pixels.size()));
    return output.good();
}

// 목적: RGB8 출력에서 무채색이어야 할 pixel의 평균 색 오차 계산
// 입력: raster: 무채색 scene의 decode 결과
// 출력: pixel별 가장 큰 channel 차이의 평균, 0~255 단위
[[nodiscard]] double meanFalseColour(const RawDecodedRaster8& raster)
{
    double total = 0.0;
    for (std::size_t index = 0; index + 2 < raster.bytes().size(); index += 3)
    {
        const auto [low, high] =
            std::minmax({raster.bytes()[index], raster.bytes()[index + 1], raster.bytes()[index + 2]});
        total += high - low;
    }
    return total / (static_cast<double>(raster.width()) * raster.height());
}

// 목적: 무채색 동심원 DNG를 product decode 경로로 처리
// 입력: name: test별 파일 이름, pattern: CFA 배치, width/height: image 크기
// 출력: decode 결과; 임시 파일은 반환 전에 삭제
[[nodiscard]] RawDecodeResult decodeNeutralDng(const std::string& name,
                                               const DngPattern& pattern,
                                               const int width,
                                               const int height)
{
    const std::filesystem::path path = std::filesystem::temp_directory_path() / name;
    const bool written = writeNeutralDng(path, renderTruth(neutralZonePlate, width, height), pattern);
    EXPECT_TRUE(written);
    RawDecodeResult result = decodeRawRaster8(path);
    std::error_code ignored;
    std::filesystem::remove(path, ignored);
    return result;
}

TEST(BayerDemosaicPortable, AcceptsOnlyStandardTwoByTwoRgbPatterns)
{
    const std::array<std::uint32_t, 4> masks{0x94949494U, 0x16161616U, 0x61616161U, 0x49494949U};
    for (std::size_t index = 0; index < masks.size(); ++index)
    {
        const std::optional<BayerPattern> pattern = bayerPatternFromFilters(masks[index], 3);
        ASSERT_TRUE(pattern.has_value()) << index;
        EXPECT_EQ(AllPatterns[index].channels, pattern->channels) << index;
        EXPECT_FALSE(bayerPatternFromFilters(masks[index], 4).has_value());
    }
    EXPECT_FALSE(bayerPatternFromFilters(0U, 3).has_value());
    EXPECT_FALSE(bayerPatternFromFilters(9U, 3).has_value());
    EXPECT_FALSE(bayerPatternFromFilters(0xB4B4B4B4U, 3).has_value());
    EXPECT_FALSE(bayerPatternFromFilters(0x94949416U, 3).has_value());
    EXPECT_FALSE(bayerPatternFromFilters(0x55555555U, 3).has_value());
}

TEST(BayerDemosaicPortable, KeepsRecordedSamplesAcrossPatternsTilesAndOddSizes)
{
    for (const auto& [width, height] : {std::pair{20, 21}, std::pair{173, 41}, std::pair{361, 187}})
    {
        const Image truth = renderTruth(paleTwigsOnSky, width, height);
        for (const BayerPattern& pattern : AllPatterns)
        {
            const Image actual = reconstruct(truth, pattern);
            for (int y = 0; y < height; ++y)
            {
                for (int x = 0; x < width; ++x)
                {
                    const std::size_t index = static_cast<std::size_t>(y) * width + x;
                    const std::size_t channel = recordedChannel(pattern, x, y);
                    ASSERT_EQ(truth.pixels[index][channel], actual.pixels[index][channel]) << x << ',' << y;
                }
            }
        }
    }
}

TEST(BayerDemosaicPortable, ReconstructsFlatColoursIncludingRangeLimits)
{
    for (const std::array<int, 3> colour : {std::array{12000, 30000, 45000},
                                            std::array{0, 0, 0},
                                            std::array{65535, 65535, 65535},
                                            std::array{65535, 0, 9}})
    {
        Image truth{200, 180, std::make_unique<std::uint16_t[][4]>(200U * 180U)};
        for (std::size_t index = 0; index < 200U * 180U; ++index)
        {
            for (std::size_t channel = 0; channel < 3; ++channel)
            {
                truth.pixels[index][channel] = static_cast<std::uint16_t>(colour[channel]);
            }
        }
        for (const BayerPattern& pattern : AllPatterns)
        {
            const Image actual = reconstruct(truth, pattern);
            int maximum = 0;
            for (std::size_t index = 0; index < 200U * 180U; ++index)
            {
                for (std::size_t channel = 0; channel < 3; ++channel)
                {
                    maximum = std::max(maximum, std::abs(int{actual.pixels[index][channel]} - colour[channel]));
                }
            }
            EXPECT_LE(maximum, 1) << colour[0] << ',' << colour[1] << ',' << colour[2];
        }
    }
}

// 같은 장면의 LibRaw AHD는 차례로 23.3, 27.9, 35.4 dB다. 기준값은 측정값보다 약 1 dB 낮게 둔다.
TEST(BayerDemosaicPortable, ReconstructionStaysCloseToGroundTruth)
{
    struct Case
    {
        const char* name;
        Scene scene;
        double minimumPsnr;
    };
    for (const Case& testCase : {Case{"zone plate", neutralZonePlate, 30.8},
                                 Case{"pale twigs", paleTwigsOnSky, 27.0},
                                 Case{"colour discs", colourDiscs, 36.1}})
    {
        const Image truth = renderTruth(testCase.scene, 361, 247);
        for (const BayerPattern& pattern : AllPatterns)
        {
            EXPECT_GE(gammaPsnr(truth, reconstruct(truth, pattern)), testCase.minimumPsnr) << testCase.name;
        }
    }
}

// 같은 DNG에서 LibRaw AHD의 평균 색 오차는 9.4이므로 교체 demosaic이 연결되지 않으면 실패한다.
TEST(BayerDemosaicPortable, ProductDecodeUsesDirectionalDemosaicForBayer)
{
    const RawDecodeResult result = decodeNeutralDng("flexraw-bayer-demosaic-test.dng", {2, {0, 1, 1, 2}}, 240, 200);

    ASSERT_TRUE(result.hasValue());
    EXPECT_EQ(240U, result.value().width());
    EXPECT_EQ(200U, result.value().height());
    EXPECT_LT(meanFalseColour(result.value()), 3.0);
}

TEST(BayerDemosaicPortable, ProductDecodeKeepsLibRawForXTrans)
{
    const DngPattern pattern{6, {1, 1, 0, 1, 1, 2, 1, 1, 2, 1, 1, 0, 2, 0, 1, 0, 2, 1,
                                 1, 1, 2, 1, 1, 0, 1, 1, 0, 1, 1, 2, 0, 2, 1, 2, 0, 1}};
    const RawDecodeResult result = decodeNeutralDng("flexraw-xtrans-demosaic-test.dng", pattern, 640, 600);

    ASSERT_TRUE(result.hasValue());
    EXPECT_EQ(640U, result.value().width());
    EXPECT_EQ(600U, result.value().height());
}

}  // namespace
}  // namespace flexraw::core::raw
