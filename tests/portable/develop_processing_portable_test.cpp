#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "develop_processing.h"
#include "develop_processing_detail.h"
#include "linear_to_srgb_float_lookup.h"

namespace flexraw::core::develop
{
namespace
{

using image::ConstRgba8ImageView;
using image::MutableRgba8ImageView;

// 목적: test reference에서 linear-light 값을 normalized sRGB로 변환
// 입력: linearValue — 변환할 linear-light 값
// 출력: IEC 61966-2-1 transfer function을 적용한 normalized 값
[[nodiscard]] float referenceLinearToSrgb(float linearValue)
{
    return linearValue <= 0.0031308F ? linearValue * 12.92F : 1.055F * std::pow(linearValue, 1.0F / 2.4F) - 0.055F;
}

// 목적: 최적화 이전 production과 같은 float 연산 순서로 8-bit channel 계산
// 입력: linearValue — 변환할 finite linear-light 값
// 출력: clamp 후 0.5F 더하기와 정수 cast를 적용한 0~255 channel 값
[[nodiscard]] int referenceScalarLinearToSrgbChannel(float linearValue)
{
    const float encodedValue = std::clamp(referenceLinearToSrgb(linearValue), 0.0F, 1.0F);
    return static_cast<int>(encodedValue * 255.0F + 0.5F);
}

// 목적: 독립 reference 식이 지정 channel로 처음 전이하는 float 입력 탐색
// 입력: channel — 전이 뒤의 1~255 sRGB channel 값
// 출력: reference projection이 channel 이상을 반환하는 최소 [0, 1] float 값
[[nodiscard]] float findReferenceLinearToSrgbTransition(int channel)
{
    std::uint32_t lowerBits = std::bit_cast<std::uint32_t>(0.0F);
    std::uint32_t upperBits = std::bit_cast<std::uint32_t>(1.0F);
    while (lowerBits < upperBits)
    {
        const std::uint32_t middleBits = lowerBits + (upperBits - lowerBits) / 2;
        if (referenceScalarLinearToSrgbChannel(std::bit_cast<float>(middleBits)) >= channel)
        {
            upperBits = middleBits;
        }
        else
        {
            lowerBits = middleBits + 1;
        }
    }
    return std::bit_cast<float>(lowerBits);
}

// 목적: Qt 없이 neutral Develop processing을 검증할 deterministic RGBA8 storage 생성
// 입력: width/height/rowStride — image geometry와 row byte 간격
// 출력: logical pixel과 padding을 포함한 caller-owned byte storage
[[nodiscard]] std::vector<std::uint8_t> makePortableTestStorage(std::uint32_t width,
                                                                std::uint32_t height,
                                                                std::size_t rowStride)
{
    std::vector<std::uint8_t> storage(rowStride * height, 0xA5);
    for (std::uint32_t row = 0; row < height; ++row)
    {
        for (std::uint32_t column = 0; column < width; ++column)
        {
            const std::size_t pixelOffset = static_cast<std::size_t>(row) * rowStride + column * 4;
            storage[pixelOffset] = static_cast<std::uint8_t>((row * 31 + column * 17 + 23) % 256);
            storage[pixelOffset + 1] = static_cast<std::uint8_t>((row * 13 + column * 47 + 61) % 256);
            storage[pixelOffset + 2] = static_cast<std::uint8_t>((row * 53 + column * 7 + 101) % 256);
            storage[pixelOffset + 3] = static_cast<std::uint8_t>((row * 19 + column * 29 + 127) % 256);
        }
    }
    return storage;
}

// 목적: point-local과 전체 neighborhood chain을 함께 활성화한 대표 parameter 생성
// 입력: 없음
// 출력: NR, Clarity, Sharpening을 포함한 valid DevelopParams
[[nodiscard]] types::DevelopParams makeCombinedStageParams()
{
    types::DevelopParams params;
    params.exposureEv = 0.25F;
    params.contrast = 0.15F;
    params.saturation = 0.2F;
    params.luminanceNoiseReduction = 0.35F;
    params.colorNoiseReduction = 0.25F;
    params.clarity = 0.4F;
    params.sharpeningAmount = 0.5F;
    params.sharpeningRadius = 2.0F;
    params.sharpeningDetail = 0.3F;
    params.sharpeningMasking = 0.2F;
    return params;
}

using ReferencePixel = std::array<float, 3>;

// 목적: 좌표를 image 안으로 제한해 reference pixel 조회
// 입력: tight pixel 배열, width/height와 범위를 벗어날 수 있는 좌표
// 출력: image edge를 복제한 pixel
[[nodiscard]] const ReferencePixel& referencePixelAt(
    const std::vector<ReferencePixel>& pixels, int width, int height, int row, int column)
{
    const int clampedRow = std::clamp(row, 0, height - 1);
    const int clampedColumn = std::clamp(column, 0, width - 1);
    return pixels[static_cast<std::size_t>(clampedRow) * static_cast<std::size_t>(width) +
                  static_cast<std::size_t>(clampedColumn)];
}

// 목적: 정사각 이웃의 channel별 평균 계산
// 입력: tight pixel 배열, width/height, 중심 좌표와 radius
// 출력: image edge를 복제한 평균
[[nodiscard]] ReferencePixel referenceAverage(
    const std::vector<ReferencePixel>& pixels, int width, int height, int row, int column, int radius)
{
    ReferencePixel sum{};
    for (int rowOffset = -radius; rowOffset <= radius; ++rowOffset)
    {
        for (int columnOffset = -radius; columnOffset <= radius; ++columnOffset)
        {
            const ReferencePixel& sample =
                referencePixelAt(pixels, width, height, row + rowOffset, column + columnOffset);
            for (std::size_t channel = 0; channel < sum.size(); ++channel)
            {
                sum[channel] += sample[channel];
            }
        }
    }
    const float count = static_cast<float>((radius * 2 + 1) * (radius * 2 + 1));
    return {sum[0] / count, sum[1] / count, sum[2] / count};
}

// 목적: reference pixel의 Rec.709 luminance 계산
// 입력: pixel — linear RGB 값
// 출력: linear-light luminance
[[nodiscard]] float referenceLuminance(const ReferencePixel& pixel)
{
    return pixel[0] * 0.2126F + pixel[1] * 0.7152F + pixel[2] * 0.0722F;
}

// 목적: 줄 buffer와 stripe 없이 전체 image에 NR→Clarity→Sharpening 식을 그대로 적용
// 입력: point-local이 끝난 tight RGBA8, width/height와 neighborhood parameter
// 출력: 최적화된 경로와 비교할 tight RGBA8
[[nodiscard]] std::vector<std::uint8_t> referenceNeighborhood(const std::vector<std::uint8_t>& source,
                                                              int width,
                                                              int height,
                                                              const types::DevelopParams& params)
{
    std::vector<ReferencePixel> current(source.size() / 4);
    for (std::size_t index = 0; index < current.size(); ++index)
    {
        for (std::size_t channel = 0; channel < 3; ++channel)
        {
            const float encoded = static_cast<float>(source[index * 4 + channel]) / 255.0F;
            current[index][channel] =
                encoded <= 0.04045F ? encoded / 12.92F : std::pow((encoded + 0.055F) / 1.055F, 2.4F);
        }
    }
    const auto replaceEachPixel = [&](const auto& calculate) {
        std::vector<ReferencePixel> next(current.size());
        for (int row = 0; row < height; ++row)
        {
            for (int column = 0; column < width; ++column)
            {
                next[static_cast<std::size_t>(row) * static_cast<std::size_t>(width) +
                     static_cast<std::size_t>(column)] = calculate(row, column);
            }
        }
        current = std::move(next);
    };

    if (params.luminanceNoiseReduction != 0.0F || params.colorNoiseReduction != 0.0F)
    {
        replaceEachPixel([&](int row, int column) {
            ReferencePixel pixel = referencePixelAt(current, width, height, row, column);
            const ReferencePixel average = referenceAverage(current, width, height, row, column, 1);
            const float luminance = referenceLuminance(pixel);
            const float localLuminance = referenceLuminance(average);
            const float target = luminance + (localLuminance - luminance) * params.luminanceNoiseReduction;
            const float scale = luminance > 0.00001F ? target / luminance : 1.0F;
            for (std::size_t channel = 0; channel < pixel.size(); ++channel)
            {
                const float chroma = average[channel] - localLuminance - (pixel[channel] - luminance);
                pixel[channel] = std::clamp(pixel[channel] * scale + chroma * params.colorNoiseReduction, 0.0F, 1.0F);
            }
            return pixel;
        });
    }
    if (params.clarity != 0.0F)
    {
        replaceEachPixel([&](int row, int column) {
            ReferencePixel pixel = referencePixelAt(current, width, height, row, column);
            const float luminance = referenceLuminance(pixel);
            const float localLuminance = referenceLuminance(referenceAverage(current, width, height, row, column, 1));
            const float midtoneWeight = 1.0F - std::abs(luminance * 2.0F - 1.0F);
            const float target =
                std::clamp(luminance + (luminance - localLuminance) * params.clarity * midtoneWeight, 0.0F, 1.0F);
            const float scale = luminance > 0.00001F ? target / luminance : 1.0F;
            return ReferencePixel{pixel[0] * scale, pixel[1] * scale, pixel[2] * scale};
        });
    }
    for (ReferencePixel& pixel : current)
    {
        for (float& channel : pixel)
        {
            channel = std::clamp(referenceLinearToSrgb(channel), 0.0F, 1.0F);
        }
    }
    if (params.sharpeningAmount != 0.0F)
    {
        const int radius = static_cast<int>(std::lround(params.sharpeningRadius));
        const float detailWeight = radius == 1 ? 0.0F : (params.sharpeningDetail + 1.0F) * 0.5F;
        replaceEachPixel([&](int row, int column) {
            ReferencePixel pixel = referencePixelAt(current, width, height, row, column);
            float difference = 0.0F;
            for (const auto& [rowOffset, columnOffset] : {std::pair{-1, 0}, {1, 0}, {0, -1}, {0, 1}})
            {
                const ReferencePixel& neighbor =
                    referencePixelAt(current, width, height, row + rowOffset, column + columnOffset);
                for (std::size_t channel = 0; channel < pixel.size(); ++channel)
                {
                    difference = std::max(difference, std::abs(pixel[channel] - neighbor[channel]));
                }
            }
            const float weight = (1.0F - params.sharpeningMasking * (1.0F - difference)) * params.sharpeningAmount;
            const ReferencePixel broad = referenceAverage(current, width, height, row, column, radius);
            const ReferencePixel fine = referenceAverage(current, width, height, row, column, 1);
            for (std::size_t channel = 0; channel < pixel.size(); ++channel)
            {
                const float broadSignal = pixel[channel] - broad[channel];
                const float fineSignal = pixel[channel] - fine[channel];
                pixel[channel] = std::clamp(
                    pixel[channel] + (broadSignal + (fineSignal - broadSignal) * detailWeight) * weight, 0.0F, 1.0F);
            }
            return pixel;
        });
    }

    std::vector<std::uint8_t> result = source;
    for (std::size_t index = 0; index < current.size(); ++index)
    {
        for (std::size_t channel = 0; channel < 3; ++channel)
        {
            result[index * 4 + channel] = static_cast<std::uint8_t>(current[index][channel] * 255.0F + 0.5F);
        }
    }
    return result;
}

// 목적: tight RGBA8 storage에 production Develop 실행
// 입력: source, width/height, parameter와 CPU permit 수
// 출력: tight RGBA8 결과, 처리 실패는 test failure로 기록
[[nodiscard]] std::vector<std::uint8_t> developTight(const std::vector<std::uint8_t>& source,
                                                     std::uint32_t width,
                                                     std::uint32_t height,
                                                     const types::DevelopParams& params,
                                                     int permits)
{
    std::vector<std::uint8_t> output(source.size());
    const std::size_t stride = static_cast<std::size_t>(width) * 4;
    const auto input = ConstRgba8ImageView::create(width, height, stride, source);
    const auto destination = MutableRgba8ImageView::create(width, height, stride, output);
    EXPECT_TRUE(input.has_value() && destination.has_value() &&
                applyDevelop(*input, *destination, params, permits).hasValue());
    return output;
}

TEST(PortableDevelopProcessingTest, CopiesNoOpLogicalPixelsWithoutChangingPadding)
{
    constexpr std::uint32_t Width = 3;
    constexpr std::uint32_t Height = 2;
    constexpr std::size_t SourceStride = 16;
    constexpr std::size_t DestinationStride = 20;
    constexpr std::uint8_t PaddingSentinel = 0x5A;
    const std::vector<std::uint8_t> sourceStorage = makePortableTestStorage(Width, Height, SourceStride);
    std::vector<std::uint8_t> destinationStorage(DestinationStride * Height, PaddingSentinel);

    const std::optional<ConstRgba8ImageView> source =
        ConstRgba8ImageView::create(Width, Height, SourceStride, sourceStorage);
    const std::optional<MutableRgba8ImageView> destination =
        MutableRgba8ImageView::create(Width, Height, DestinationStride, destinationStorage);
    ASSERT_TRUE(source.has_value());
    ASSERT_TRUE(destination.has_value());

    const DevelopProcessingResult result = applyDevelop(*source, *destination, types::DevelopParams{}, 1);

    ASSERT_TRUE(result.hasValue());
    for (std::uint32_t row = 0; row < Height; ++row)
    {
        EXPECT_TRUE(
            std::equal(source->rowBytes(row).begin(), source->rowBytes(row).end(), destination->rowBytes(row).begin()));
        const std::size_t paddingBegin = static_cast<std::size_t>(row) * DestinationStride + Width * 4;
        const std::size_t paddingEnd = static_cast<std::size_t>(row + 1) * DestinationStride;
        EXPECT_TRUE(std::all_of(destinationStorage.begin() + static_cast<std::ptrdiff_t>(paddingBegin),
                                destinationStorage.begin() + static_cast<std::ptrdiff_t>(paddingEnd),
                                [=](std::uint8_t value) { return value == PaddingSentinel; }));
    }
}

TEST(PortableDevelopProcessingTest, KeepsCombinedStageOutputEquivalentAcrossGrantedPermitBounds)
{
    constexpr std::uint32_t Width = 9;
    constexpr std::uint32_t Height = 129;
    constexpr std::size_t RowStride = Width * 4;
    const std::vector<std::uint8_t> sourceStorage = makePortableTestStorage(Width, Height, RowStride);
    std::vector<std::uint8_t> serialStorage(RowStride * Height);
    std::vector<std::uint8_t> boundedStorage(RowStride * Height);
    const std::optional<ConstRgba8ImageView> source =
        ConstRgba8ImageView::create(Width, Height, RowStride, sourceStorage);
    const std::optional<MutableRgba8ImageView> serial =
        MutableRgba8ImageView::create(Width, Height, RowStride, serialStorage);
    const std::optional<MutableRgba8ImageView> bounded =
        MutableRgba8ImageView::create(Width, Height, RowStride, boundedStorage);
    ASSERT_TRUE(source.has_value());
    ASSERT_TRUE(serial.has_value());
    ASSERT_TRUE(bounded.has_value());
    const types::DevelopParams params = makeCombinedStageParams();

    const DevelopProcessingResult serialResult = applyDevelop(*source, *serial, params, 1);
    const DevelopProcessingResult boundedResult = applyDevelop(*source, *bounded, params, 4);

    ASSERT_TRUE(serialResult.hasValue());
    ASSERT_TRUE(boundedResult.hasValue());
    EXPECT_EQ(serialStorage, boundedStorage);
    EXPECT_NE(sourceStorage, boundedStorage);
    for (std::uint32_t row = 0; row < Height; ++row)
    {
        for (std::uint32_t column = 0; column < Width; ++column)
        {
            const std::size_t alphaOffset = static_cast<std::size_t>(row) * RowStride + column * 4 + 3;
            EXPECT_EQ(sourceStorage[alphaOffset], boundedStorage[alphaOffset]);
        }
    }
}

// 목적: 줄 단위 처리가 전체 image 기준 식과 같은 결과를 내고 분할 방식에 영향받지 않는지 검증
// 입력: 단계 조합 7가지, radius 1~3, 이웃보다 작은 image부터 여러 stripe에 걸친 image
// 출력: 기준과 channel당 최대 1 차이, permit 수가 다른 결과끼리는 byte-exact
TEST(PortableDevelopProcessingTest, MatchesFullFrameNeighborhoodReferenceForEveryStageCombination)
{
    constexpr std::array<std::pair<std::uint32_t, std::uint32_t>, 6> Sizes{
        {{1, 1}, {2, 3}, {5, 2}, {33, 64}, {31, 65}, {70, 200}}};
    for (const auto& [width, height] : Sizes)
    {
        std::vector<std::uint8_t> source = makePortableTestStorage(width, height, std::size_t{width} * 4);
        std::fill_n(source.begin(), 3, std::uint8_t{0});
        for (int stages = 1; stages < 8; ++stages)
        {
            for (int radius = 1; radius <= ((stages & 4) != 0 ? 3 : 1); ++radius)
            {
                SCOPED_TRACE(testing::Message() << width << "x" << height << " stages=" << stages << " r=" << radius);
                const types::DevelopParams combined = makeCombinedStageParams();
                types::DevelopParams params;
                params.luminanceNoiseReduction = (stages & 1) != 0 ? combined.luminanceNoiseReduction : 0.0F;
                params.colorNoiseReduction = (stages & 1) != 0 ? combined.colorNoiseReduction : 0.0F;
                params.clarity = (stages & 2) != 0 ? combined.clarity : 0.0F;
                params.sharpeningAmount = (stages & 4) != 0 ? combined.sharpeningAmount : 0.0F;
                params.sharpeningRadius = static_cast<float>(radius);
                params.sharpeningDetail = combined.sharpeningDetail;
                params.sharpeningMasking = combined.sharpeningMasking;

                const std::vector<std::uint8_t> expected =
                    referenceNeighborhood(source, static_cast<int>(width), static_cast<int>(height), params);
                const std::vector<std::uint8_t> serial = developTight(source, width, height, params, 1);
                int largestDifference = 0;
                for (std::size_t index = 0; index < expected.size(); ++index)
                {
                    largestDifference = std::max(largestDifference, std::abs(expected[index] - serial[index]));
                }
                EXPECT_LE(largestDifference, 1);
                for (const int permits : {2, 3, 16})
                {
                    EXPECT_EQ(serial, developTight(source, width, height, params, permits));
                }
            }
        }
    }
}

// 목적: radius-one Sharpening specialization의 stripe boundary와 permit 동등성 검증
// 입력: 64-row boundary를 넘는 RGBA8 source와 c1/c4 execution grant
// 출력: c1/c4 RGB·alpha 결과가 byte-exact하면 성공
TEST(PortableDevelopProcessingTest, KeepsRadiusOneSharpeningEquivalentAcrossGrantedPermitBounds)
{
    constexpr std::uint32_t Width = 9;
    constexpr std::uint32_t Height = 129;
    constexpr std::size_t RowStride = Width * 4;
    const std::vector<std::uint8_t> sourceStorage = makePortableTestStorage(Width, Height, RowStride);
    std::vector<std::uint8_t> serialStorage(RowStride * Height);
    std::vector<std::uint8_t> boundedStorage(RowStride * Height);
    const std::optional<ConstRgba8ImageView> source =
        ConstRgba8ImageView::create(Width, Height, RowStride, sourceStorage);
    const std::optional<MutableRgba8ImageView> serial =
        MutableRgba8ImageView::create(Width, Height, RowStride, serialStorage);
    const std::optional<MutableRgba8ImageView> bounded =
        MutableRgba8ImageView::create(Width, Height, RowStride, boundedStorage);
    ASSERT_TRUE(source.has_value());
    ASSERT_TRUE(serial.has_value());
    ASSERT_TRUE(bounded.has_value());
    types::DevelopParams params;
    params.sharpeningAmount = 0.5F;
    params.sharpeningRadius = 1.0F;
    params.sharpeningDetail = 0.3F;
    params.sharpeningMasking = 0.2F;

    const DevelopProcessingResult serialResult = applyDevelop(*source, *serial, params, 1);
    const DevelopProcessingResult boundedResult = applyDevelop(*source, *bounded, params, 4);

    ASSERT_TRUE(serialResult.hasValue());
    ASSERT_TRUE(boundedResult.hasValue());
    EXPECT_EQ(serialStorage, boundedStorage);
    EXPECT_NE(sourceStorage, boundedStorage);
}

TEST(PortableDevelopProcessingTest, PreservesNeutralValidationErrors)
{
    std::vector<std::uint8_t> sourceStorage(4, 0);
    std::vector<std::uint8_t> destinationStorage(4, 0);
    const std::optional<ConstRgba8ImageView> source = ConstRgba8ImageView::create(1, 1, 4, sourceStorage);
    const std::optional<MutableRgba8ImageView> destination = MutableRgba8ImageView::create(1, 1, 4, destinationStorage);
    ASSERT_TRUE(source.has_value());
    ASSERT_TRUE(destination.has_value());

    types::DevelopParams invalidParams;
    invalidParams.exposureEv = std::numeric_limits<float>::infinity();
    const DevelopProcessingResult invalidParamsResult = applyDevelop(*source, *destination, invalidParams, 1);
    const DevelopProcessingResult invalidGrantResult = applyDevelop(*source, *destination, types::DevelopParams{}, 0);

    ASSERT_TRUE(invalidParamsResult.hasError());
    ASSERT_TRUE(invalidGrantResult.hasError());
    EXPECT_EQ(DevelopProcessingErrorCode::InvalidParameters, invalidParamsResult.error().code);
    EXPECT_EQ(DevelopProcessingErrorCode::InvalidExecutionGrant, invalidGrantResult.error().code);
}

TEST(PortableDevelopProcessingTest, ReportsCumulativeHaloForEnabledNeighborhoodStages)
{
    types::DevelopParams params;
    EXPECT_EQ(0U, requiredDevelopInputHalo(params));

    params.luminanceNoiseReduction = 0.25F;
    EXPECT_EQ(1U, requiredDevelopInputHalo(params));

    params.clarity = 0.5F;
    EXPECT_EQ(2U, requiredDevelopInputHalo(params));

    params.sharpeningAmount = 0.75F;
    params.sharpeningRadius = 2.4F;
    EXPECT_EQ(4U, requiredDevelopInputHalo(params));
}

TEST(PortableDevelopProcessingTest, MatchesLinearToSrgbReferenceAtEveryTransitionAndAdjacentFloat)
{
    constexpr int ChannelValueCount = 256;
    for (int channel = 1; channel < ChannelValueCount; ++channel)
    {
        const float transition = findReferenceLinearToSrgbTransition(channel);
        const std::array<float, 3> samples{
            std::nextafter(transition, 0.0F),
            transition,
            std::nextafter(transition, 1.0F),
        };
        for (float sample : samples)
        {
            SCOPED_TRACE(::testing::Message() << "channel=" << channel << " sample=" << sample);
            EXPECT_EQ(referenceScalarLinearToSrgbChannel(sample), detail::projectLinearToSrgbChannel(sample));
        }
    }
}

TEST(PortableDevelopProcessingTest, KeepsFloatLinearToSrgbLookupWithinToleranceAcrossUnitRange)
{
    constexpr std::uint32_t BitStride = 251;
    constexpr float Tolerance = 1.0e-6F;
    const std::uint32_t endBits = std::bit_cast<std::uint32_t>(1.0F);
    float maximumError = 0.0F;
    for (std::uint32_t bits = 0; bits <= endBits; bits += BitStride)
    {
        const float sample = std::bit_cast<float>(bits);
        maximumError =
            std::max(maximumError, std::abs(detail::encodeLinearToSrgb(sample) - referenceLinearToSrgb(sample)));
    }
    EXPECT_LE(maximumError, Tolerance);

    for (const float sample :
         {std::nextafter(0.0031308F, 0.0F), 0.0031308F, std::nextafter(0.0031308F, 1.0F), std::nextafter(1.0F, 0.0F)})
    {
        EXPECT_NEAR(referenceLinearToSrgb(sample), detail::encodeLinearToSrgb(sample), Tolerance);
    }
}

TEST(PortableDevelopProcessingTest, ClampsFloatLinearToSrgbLookupOutsideUnitRange)
{
    for (const float sample : {std::numeric_limits<float>::lowest(), -1.0F, -0.0F, 0.0F})
    {
        EXPECT_EQ(0.0F, detail::encodeLinearToSrgb(sample));
    }
    for (const float sample :
         {1.0F, std::nextafter(1.0F, 2.0F), std::numeric_limits<float>::max(), std::numeric_limits<float>::infinity()})
    {
        EXPECT_EQ(1.0F, detail::encodeLinearToSrgb(sample));
    }
    EXPECT_TRUE(std::isnan(detail::encodeLinearToSrgb(std::numeric_limits<float>::quiet_NaN())));
}

TEST(PortableDevelopProcessingTest, MatchesLinearToSrgbReferenceAtEveryLookupBucketEdge)
{
    constexpr std::size_t LookupSize = 65536;
    constexpr float LookupScale = static_cast<float>(LookupSize - 1);
    for (std::size_t index = 0; index < LookupSize; ++index)
    {
        const float edge = static_cast<float>(index) / LookupScale;
        SCOPED_TRACE(::testing::Message() << "bucket=" << index);
        EXPECT_EQ(referenceScalarLinearToSrgbChannel(edge), detail::projectLinearToSrgbChannel(edge));
        if (index > 0)
        {
            const float before = std::nextafter(edge, 0.0F);
            EXPECT_EQ(referenceScalarLinearToSrgbChannel(before), detail::projectLinearToSrgbChannel(before));
        }
        if (index + 1 < LookupSize)
        {
            const float after = std::nextafter(edge, 1.0F);
            EXPECT_EQ(referenceScalarLinearToSrgbChannel(after), detail::projectLinearToSrgbChannel(after));
        }
    }
}

TEST(PortableDevelopProcessingTest, MatchesLinearToSrgbReferenceAtFiniteClampEndpoints)
{
    const std::array<float, 10> samples{
        std::numeric_limits<float>::lowest(),
        -1.0F,
        -std::numeric_limits<float>::denorm_min(),
        -0.0F,
        0.0F,
        std::numeric_limits<float>::denorm_min(),
        std::nextafter(1.0F, 0.0F),
        1.0F,
        std::nextafter(1.0F, std::numeric_limits<float>::max()),
        std::numeric_limits<float>::max(),
    };
    for (float sample : samples)
    {
        SCOPED_TRACE(::testing::Message() << "sample=" << sample);
        EXPECT_EQ(referenceScalarLinearToSrgbChannel(sample), detail::projectLinearToSrgbChannel(sample));
    }
}

}  // namespace
}  // namespace flexraw::core::develop
