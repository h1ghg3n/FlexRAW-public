#include "bounded_float32_neighborhood.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <vector>

#include "develop_processing_detail.h"
#include "neighborhood_row_kernels.h"

namespace flexraw::core::develop
{
namespace
{

constexpr int RgbaChannelCount = 4;
constexpr int RgbChannelCount = 3;
constexpr int LuminanceChannel = 3;
constexpr int BufferedChannelCount = 4;
constexpr int StripeRowCount = 64;
constexpr std::size_t SrgbChannelValueCount = 256;
constexpr int MaximumSharpeningKernelRadius = 3;
// 이웃 조회에는 최대 3 pixel이면 충분하며, 16은 줄 간격을 64 byte 배수로 맞추기 위한 값이다.
constexpr int RowPadding = 16;

// 목적: 8-bit sRGB channel 전체의 linear-light lookup table 생성
// 입력: 없음
// 출력: channel 값을 index로 사용하는 256-entry table
[[nodiscard]] std::array<float, SrgbChannelValueCount> buildSrgbToLinearLookup()
{
    std::array<float, SrgbChannelValueCount> lookup{};
    for (std::size_t channel = 0; channel < lookup.size(); ++channel)
    {
        const float encoded = static_cast<float>(channel) / 255.0F;
        lookup[channel] = encoded <= 0.04045F ? encoded / 12.92F : std::pow((encoded + 0.055F) / 1.055F, 2.4F);
    }
    return lookup;
}

const std::array<float, SrgbChannelValueCount> SrgbToLinearLookup = buildSrgbToLinearLookup();

// 목적: 8-bit sRGB channel을 linear-light로 바꿨다가 되돌린 normalized sRGB 값 준비
// 입력: 없음
// 출력: NR/Clarity 없이 Sharpening할 때 std::pow 경로와 bit-exact한 256-entry table
[[nodiscard]] std::array<float, SrgbChannelValueCount> buildSrgbRoundTripLookup()
{
    std::array<float, SrgbChannelValueCount> lookup{};
    for (std::size_t channel = 0; channel < lookup.size(); ++channel)
    {
        const float linear = SrgbToLinearLookup[channel];
        const float encoded = linear <= 0.0031308F ? linear * 12.92F : 1.055F * std::pow(linear, 1.0F / 2.4F) - 0.055F;
        lookup[channel] = std::clamp(encoded, 0.0F, 1.0F);
    }
    return lookup;
}

const std::array<float, SrgbChannelValueCount> SrgbRoundTripLookup = buildSrgbRoundTripLookup();

// 목적: 좌우 여유를 포함한 channel 한 줄의 float 수 계산
// 입력: width — image 너비
// 출력: RowPadding 배수인 줄 간격
[[nodiscard]] std::size_t paddedRowStride(int width)
{
    const std::size_t required = static_cast<std::size_t>(width) + 2 * RowPadding;
    return (required + RowPadding - 1) / RowPadding * RowPadding;
}

// 다음 단계가 이웃으로 읽는 최근 몇 줄만 channel별로 보관한다.
class RowWindow
{
public:
    // 목적: 지정한 줄 수만 순환해 쓰는 storage 준비
    // 입력: width — image 너비, rowCapacity — 동시에 보관할 줄 수, 쓰지 않는 단계는 0
    // 출력: 비어 있는 window
    RowWindow(int width, int rowCapacity)
        : m_stride(paddedRowStride(width)),
          m_rowCapacity(rowCapacity),
          m_values(m_stride * static_cast<std::size_t>(rowCapacity) * BufferedChannelCount)
    {}

    // 목적: 새 row 범위를 처음부터 계산하도록 시작 위치 지정
    // 입력: firstRow — 다음에 만들 global row
    // 출력: 이전 범위의 줄을 무효화한 window
    void restart(int firstRow)
    {
        m_nextRow = firstRow;
    }

    // 목적: 다음에 만들어야 할 global row 조회
    // 입력: 없음
    // 출력: 아직 채우지 않은 첫 row
    [[nodiscard]] int nextRow() const
    {
        return m_nextRow;
    }

    // 목적: 현재 row를 완성하고 다음 row로 이동
    // 입력: 없음
    // 출력: 1 증가한 다음 row
    void finishRow()
    {
        ++m_nextRow;
    }

    // 목적: 보관 중인 global row의 channel 줄 조회
    // 입력: 최근 rowCapacity 안의 row와 channel
    // 출력: 앞뒤로 RowPadding만큼 접근할 수 있는 줄 pointer
    [[nodiscard]] float* channel(int row, int channelIndex)
    {
        const std::size_t slot = static_cast<std::size_t>(row % m_rowCapacity) * BufferedChannelCount +
                                 static_cast<std::size_t>(channelIndex);
        return m_values.data() + slot * m_stride + RowPadding;
    }

    // 목적: 보관 중인 global row의 RGB 줄을 함께 조회
    // 입력: 최근 rowCapacity 안의 row
    // 출력: RGB 줄 pointer
    [[nodiscard]] detail::ConstRgbRows rgb(int row)
    {
        return {channel(row, 0), channel(row, 1), channel(row, 2)};
    }

private:
    std::size_t m_stride;
    int m_rowCapacity;
    int m_nextRow{0};
    std::vector<float> m_values;
};

// worker 하나가 소유한다. 출력 줄에 필요한 앞 단계 줄만 순서대로 만들며 결과는 row 범위를 나누는 방식과 무관하다.
class NeighborhoodRowPipeline
{
public:
    // 목적: 활성 단계에 필요한 줄 buffer와 worker 전용 scratch 준비
    // 입력: 검증된 view와 parameter, point-local 줄을 만드는 함수; 모두 pipeline보다 오래 유지
    // 출력: 여러 row 범위에 재사용할 수 있는 pipeline
    NeighborhoodRowPipeline(const Rgba8NeighborhoodView& view,
                            const Float32NeighborhoodParameters& params,
                            const Rgba8RowPreparer& prepareRow)
        : m_view(view),
          m_params(params),
          m_prepareRow(prepareRow),
          m_noiseEnabled(params.luminanceNoiseReduction != 0.0F || params.colorNoiseReduction != 0.0F),
          m_clarityEnabled(params.clarity != 0.0F),
          m_sharpeningRadius(params.sharpeningAmount != 0.0F ? static_cast<int>(std::lround(params.sharpeningRadius))
                                                             : 0),
          m_source(view.width, rowCapacityFor(m_noiseEnabled || m_clarityEnabled)),
          m_noiseReduced(view.width, m_noiseEnabled ? rowCapacityFor(m_clarityEnabled) : 0),
          m_clarity(view.width, m_clarityEnabled ? rowCapacityFor(false) : 0),
          m_preparedRow(static_cast<std::size_t>(view.width) * RgbaChannelCount),
          m_scratchStride(paddedRowStride(view.width)),
          m_scratch(m_scratchStride * ScratchRowCount)
    {}

    // 목적: half-open row 범위의 최종 RGBA8 결과 계산
    // 입력: firstRow/lastRow — 출력할 global row 범위
    // 출력: 범위를 모두 쓰면 true, point-local 줄 준비에 실패하면 false
    [[nodiscard]] bool process(int firstRow, int lastRow)
    {
        const int firstClarityRow = std::max(0, firstRow - m_sharpeningRadius);
        const int firstNoiseRow = std::max(0, firstClarityRow - (m_clarityEnabled ? 1 : 0));
        m_clarity.restart(firstClarityRow);
        m_noiseReduced.restart(firstNoiseRow);
        m_source.restart(std::max(0, firstNoiseRow - (m_noiseEnabled ? 1 : 0)));

        for (int row = firstRow; row < lastRow; ++row)
        {
            if (!advanceFinalInput(row + m_sharpeningRadius))
            {
                return false;
            }
            if (m_sharpeningRadius == 0)
            {
                writeLinearRow(row);
            }
            else
            {
                writeSharpenedRow(row);
            }
        }
        return true;
    }

private:
    enum class Consumer : std::uint8_t
    {
        NoiseReduction,
        Clarity,
        Sharpening,
        Output,
    };

    static constexpr int ScratchRowCount = 6;

    // 목적: 다음 단계가 이웃 줄을 읽을 수 있는 window 크기 결정
    // 입력: feedsThreeByThree — 다음 단계가 NR 또는 Clarity인지 여부
    // 출력: 동시에 보관할 줄 수
    [[nodiscard]] int rowCapacityFor(bool feedsThreeByThree) const
    {
        return feedsThreeByThree ? 3 : m_sharpeningRadius * 2 + 1;
    }

    // 목적: worker 전용 임시 줄 조회
    // 입력: index — ScratchRowCount 미만의 줄 번호
    // 출력: 앞뒤로 RowPadding만큼 접근할 수 있는 줄 pointer
    [[nodiscard]] float* scratch(int index)
    {
        return m_scratch.data() + static_cast<std::size_t>(index) * m_scratchStride + RowPadding;
    }

    // 목적: 활성화된 마지막 linear 단계의 window 선택
    // 입력: 없음
    // 출력: Sharpening 또는 최종 projection의 입력
    [[nodiscard]] RowWindow& finalInput()
    {
        if (m_clarityEnabled)
        {
            return m_clarity;
        }
        return m_noiseEnabled ? m_noiseReduced : m_source;
    }

    // 목적: 최종 단계가 읽을 줄까지 앞 단계를 진행
    // 입력: lastRow — 포함해야 할 마지막 global row, image 끝을 넘을 수 있음
    // 출력: 준비되면 true, point-local 줄 준비에 실패하면 false
    [[nodiscard]] bool advanceFinalInput(int lastRow)
    {
        return m_clarityEnabled ? advanceClarity(lastRow) : advanceClarityInput(lastRow);
    }

    // 목적: Clarity 바로 앞 단계를 진행
    // 입력: lastRow — 포함해야 할 마지막 global row
    // 출력: 준비되면 true, point-local 줄 준비에 실패하면 false
    [[nodiscard]] bool advanceClarityInput(int lastRow)
    {
        return m_noiseEnabled ? advanceNoiseReduction(lastRow) : advanceSource(lastRow);
    }

    // 목적: 마지막 linear 단계의 결과를 읽는 쪽 결정
    // 입력: 없음
    // 출력: Sharpening이 켜져 있으면 Sharpening, 아니면 Output
    [[nodiscard]] Consumer finalConsumer() const
    {
        return m_sharpeningRadius > 0 ? Consumer::Sharpening : Consumer::Output;
    }

    // 목적: 완성된 줄을 읽는 단계에 맞춰 luminance, sRGB 변환과 좌우 여유 준비
    // 입력: window와 이를 읽는 단계, 값이 이미 sRGB인지 여부
    // 출력: 다음 단계가 이웃으로 읽을 수 있는 줄
    void finishRowFor(Consumer consumer, RowWindow& window, bool alreadyEncoded)
    {
        const int row = window.nextRow();
        if (consumer == Consumer::Clarity)
        {
            float* luminanceRow = window.channel(row, LuminanceChannel);
            detail::calculateLuminanceRow(window.rgb(row), luminanceRow, m_view.width);
            detail::padRowEdges(luminanceRow, m_view.width, 1);
        }
        else if (consumer != Consumer::Output)
        {
            const bool sharpens = consumer == Consumer::Sharpening;
            for (int channel = 0; channel < RgbChannelCount; ++channel)
            {
                float* values = window.channel(row, channel);
                if (sharpens && !alreadyEncoded)
                {
                    detail::encodeLinearRow(values, m_view.width);
                }
                detail::padRowEdges(values, m_view.width, sharpens ? m_sharpeningRadius : 1);
            }
        }
        window.finishRow();
    }

    // 목적: point-local RGBA8 결과를 Float32 channel 줄로 변환
    // 입력: lastRow — 포함해야 할 마지막 global row
    // 출력: 준비되면 true, point-local 줄 준비에 실패하면 false
    [[nodiscard]] bool advanceSource(int lastRow)
    {
        Consumer consumer = finalConsumer();
        if (m_noiseEnabled)
        {
            consumer = Consumer::NoiseReduction;
        }
        else if (m_clarityEnabled)
        {
            consumer = Consumer::Clarity;
        }
        // Sharpening만 적용하면 입력이 256개 값뿐이므로 보간 없이 encoded 값을 바로 읽는다.
        const bool sourceIsEncoded = consumer == Consumer::Sharpening;
        const std::array<float, SrgbChannelValueCount>& lookup =
            sourceIsEncoded ? SrgbRoundTripLookup : SrgbToLinearLookup;
        const int endRow = std::min(lastRow, m_view.height - 1);
        while (m_source.nextRow() <= endRow)
        {
            const int row = m_source.nextRow();
            if (!m_prepareRow(row, m_preparedRow.data()))
            {
                return false;
            }
            float* red = m_source.channel(row, 0);
            float* green = m_source.channel(row, 1);
            float* blue = m_source.channel(row, 2);
            const std::uint8_t* pixel = m_preparedRow.data();
            for (int column = 0; column < m_view.width; ++column, pixel += RgbaChannelCount)
            {
                red[column] = lookup[pixel[0]];
                green[column] = lookup[pixel[1]];
                blue[column] = lookup[pixel[2]];
            }
            finishRowFor(consumer, m_source, sourceIsEncoded);
        }
        return true;
    }

    // 목적: source window의 3x3 이웃으로 NR 줄 계산
    // 입력: lastRow — 포함해야 할 마지막 global row
    // 출력: 준비되면 true, 앞 단계가 실패하면 false
    [[nodiscard]] bool advanceNoiseReduction(int lastRow)
    {
        const int width = m_view.width;
        const int endRow = std::min(lastRow, m_view.height - 1);
        while (m_noiseReduced.nextRow() <= endRow)
        {
            const int row = m_noiseReduced.nextRow();
            if (!advanceSource(row + 1))
            {
                return false;
            }
            for (int channel = 0; channel < RgbChannelCount; ++channel)
            {
                sumNeighborRows(m_source, row, channel, scratch(channel));
            }
            float* localLuminance = scratch(3);
            float* sourceLuminance = scratch(4);
            float* scale = scratch(5);
            detail::calculateNoiseReductionScale(m_source.rgb(row),
                                                 {scratch(0), scratch(1), scratch(2)},
                                                 m_params.luminanceNoiseReduction,
                                                 localLuminance,
                                                 sourceLuminance,
                                                 scale,
                                                 width);
            for (int channel = 0; channel < RgbChannelCount; ++channel)
            {
                detail::reduceNoiseInChannel(m_source.channel(row, channel),
                                             scratch(channel),
                                             localLuminance,
                                             sourceLuminance,
                                             scale,
                                             m_params.colorNoiseReduction,
                                             m_noiseReduced.channel(row, channel),
                                             width);
            }
            finishRowFor(m_clarityEnabled ? Consumer::Clarity : finalConsumer(), m_noiseReduced, false);
        }
        return true;
    }

    // 목적: 앞 단계 luminance의 3x3 이웃으로 Clarity 줄 계산
    // 입력: lastRow — 포함해야 할 마지막 global row
    // 출력: 준비되면 true, 앞 단계가 실패하면 false
    [[nodiscard]] bool advanceClarity(int lastRow)
    {
        const int width = m_view.width;
        RowWindow& input = m_noiseEnabled ? m_noiseReduced : m_source;
        float* columnSums = scratch(0);
        float* scale = scratch(1);
        const int endRow = std::min(lastRow, m_view.height - 1);
        while (m_clarity.nextRow() <= endRow)
        {
            const int row = m_clarity.nextRow();
            if (!advanceClarityInput(row + 1))
            {
                return false;
            }
            sumNeighborRows(input, row, LuminanceChannel, columnSums);
            detail::calculateClarityScale(
                input.channel(row, LuminanceChannel), columnSums, m_params.clarity, scale, width);
            for (int channel = 0; channel < RgbChannelCount; ++channel)
            {
                detail::scaleRow(input.channel(row, channel), scale, m_clarity.channel(row, channel), width);
            }
            finishRowFor(finalConsumer(), m_clarity, false);
        }
        return true;
    }

    // 목적: image 위아래 끝을 복제하며 세로 3줄 합 계산
    // 입력: window와 중심 row, channel
    // 출력: sums 줄
    void sumNeighborRows(RowWindow& window, int row, int channel, float* sums)
    {
        detail::sumThreeRows(window.channel(std::max(row - 1, 0), channel),
                             window.channel(row, channel),
                             window.channel(std::min(row + 1, m_view.height - 1), channel),
                             sums,
                             m_view.width);
    }

    // 목적: Sharpening radius 전체의 세로 합을 좌우 여유까지 계산
    // 입력: window와 중심 row, channel
    // 출력: [-radius, width + radius) 범위의 sums 줄
    void sumRadiusRows(RowWindow& window, int row, int channel, float* sums)
    {
        const int radius = m_sharpeningRadius;
        std::fill(sums - radius, sums + m_view.width + radius, 0.0F);
        // 이전 합에서 빼고 더하면 오차가 쌓여 row 범위 분할에 따라 결과가 달라지므로 매번 새로 더한다.
        for (int offset = -radius; offset <= radius; ++offset)
        {
            const float* values = window.channel(std::clamp(row + offset, 0, m_view.height - 1), channel);
            for (int column = -radius; column < m_view.width + radius; ++column)
            {
                sums[column] += values[column];
            }
        }
    }

    // 목적: alpha를 읽을 source 줄 조회
    // 입력: row — global row
    // 출력: RGBA8 source 줄
    [[nodiscard]] const std::uint8_t* originalRow(int row) const
    {
        return m_view.sourcePixels + static_cast<std::ptrdiff_t>(row) * m_view.sourceBytesPerLine;
    }

    // 목적: 결과를 쓸 destination 줄 조회
    // 입력: row — global row
    // 출력: RGBA8 destination 줄
    [[nodiscard]] std::uint8_t* outputRow(int row) const
    {
        return m_view.destinationPixels + static_cast<std::ptrdiff_t>(row) * m_view.destinationBytesPerLine;
    }

    // 목적: Sharpening이 없을 때 linear 줄을 최종 RGBA8로 투영
    // 입력: row — 출력할 global row
    // 출력: destination row 갱신
    void writeLinearRow(int row)
    {
        const detail::ConstRgbRows source = finalInput().rgb(row);
        const std::uint8_t* original = originalRow(row);
        std::uint8_t* pixel = outputRow(row);
        for (int column = 0; column < m_view.width; ++column, original += RgbaChannelCount, pixel += RgbaChannelCount)
        {
            pixel[0] = detail::projectLinearToSrgbChannel(source.red[column]);
            pixel[1] = detail::projectLinearToSrgbChannel(source.green[column]);
            pixel[2] = detail::projectLinearToSrgbChannel(source.blue[column]);
            pixel[3] = original[3];
        }
    }

    // 목적: normalized sRGB 이웃으로 Sharpening을 적용해 최종 RGBA8로 투영
    // 입력: row — 출력할 global row
    // 출력: destination row 갱신
    void writeSharpenedRow(int row)
    {
        const int width = m_view.width;
        RowWindow& input = finalInput();
        float* fineSums = scratch(0);
        float* broadSums = scratch(1);
        float* weights = scratch(2);
        std::fill(weights, weights + width, 0.0F);
        if (m_params.sharpeningMasking != 0.0F)
        {
            for (int channel = 0; channel < RgbChannelCount; ++channel)
            {
                detail::accumulateEdgeDifference(input.channel(std::max(row - 1, 0), channel),
                                                 input.channel(row, channel),
                                                 input.channel(std::min(row + 1, m_view.height - 1), channel),
                                                 weights,
                                                 width);
            }
        }
        detail::calculateEdgeWeight(weights, m_params.sharpeningMasking, width);

        const detail::WideSharpeningOptions wideOptions{
            m_sharpeningRadius, m_params.sharpeningAmount, (m_params.sharpeningDetail + 1.0F) * 0.5F};
        for (int channel = 0; channel < RgbChannelCount; ++channel)
        {
            const float* source = input.channel(row, channel);
            float* result = scratch(3 + channel);
            if (m_sharpeningRadius == 1)
            {
                detail::sharpenRadiusOne(input.channel(std::max(row - 1, 0), channel),
                                         source,
                                         input.channel(std::min(row + 1, m_view.height - 1), channel),
                                         weights,
                                         m_params.sharpeningAmount,
                                         result,
                                         width);
                continue;
            }
            sumNeighborRows(input, row, channel, fineSums);
            sumRadiusRows(input, row, channel, broadSums);
            detail::sharpenWideRadius(source, broadSums, fineSums, weights, wideOptions, result, width);
        }
        detail::packRgba8Row({scratch(3), scratch(4), scratch(5)}, originalRow(row), outputRow(row), width);
    }

    const Rgba8NeighborhoodView& m_view;
    const Float32NeighborhoodParameters& m_params;
    const Rgba8RowPreparer& m_prepareRow;
    bool m_noiseEnabled;
    bool m_clarityEnabled;
    int m_sharpeningRadius;
    RowWindow m_source;
    RowWindow m_noiseReduced;
    RowWindow m_clarity;
    std::vector<std::uint8_t> m_preparedRow;
    std::size_t m_scratchStride;
    std::vector<float> m_scratch;
};

// 목적: caller-owned RGBA8 view와 execution bound 불변조건 검증
// 입력: view와 Float32 neighborhood parameter
// 출력: 없음, 위반 시 invalid_argument 예외
void validateInputs(const Rgba8NeighborhoodView& view, const Float32NeighborhoodParameters& params)
{
    if (view.sourcePixels == nullptr || view.destinationPixels == nullptr || view.width <= 0 || view.height <= 0)
    {
        throw std::invalid_argument("Float32 neighborhood image view is invalid.");
    }
    if (view.sourcePixels == view.destinationPixels)
    {
        throw std::invalid_argument("Float32 neighborhood source and destination must not alias.");
    }
    if (view.width > std::numeric_limits<int>::max() / RgbaChannelCount)
    {
        throw std::invalid_argument("Float32 neighborhood image width is too large.");
    }

    const std::ptrdiff_t minimumBytesPerLine =
        static_cast<std::ptrdiff_t>(view.width) * static_cast<std::ptrdiff_t>(RgbaChannelCount);
    if (view.sourceBytesPerLine < minimumBytesPerLine || view.destinationBytesPerLine < minimumBytesPerLine)
    {
        throw std::invalid_argument("Float32 neighborhood image stride is invalid.");
    }
    if (params.grantedCpuPermits <= 0)
    {
        throw std::invalid_argument("Float32 neighborhood CPU permit count must be positive.");
    }
    if (params.sharpeningAmount != 0.0F &&
        (!std::isfinite(params.sharpeningRadius) || static_cast<int>(std::lround(params.sharpeningRadius)) < 1 ||
         static_cast<int>(std::lround(params.sharpeningRadius)) > MaximumSharpeningKernelRadius))
    {
        throw std::invalid_argument("Float32 neighborhood sharpening radius is invalid.");
    }
}

}  // namespace

int boundedFloat32NeighborhoodTaskCount(int imageHeight)
{
    if (imageHeight <= 0)
    {
        throw std::invalid_argument("Float32 neighborhood image height must be positive.");
    }
    return 1 + (imageHeight - 1) / StripeRowCount;
}

bool applyBoundedFloat32Neighborhood(const Rgba8NeighborhoodView& view,
                                     const Float32NeighborhoodParameters& params,
                                     const Rgba8RowPreparer& prepareRow)
{
    validateInputs(view, params);
    if (params.luminanceNoiseReduction == 0.0F && params.colorNoiseReduction == 0.0F && params.clarity == 0.0F &&
        params.sharpeningAmount == 0.0F)
    {
        throw std::invalid_argument("Float32 neighborhood requires an enabled stage.");
    }
    if (!prepareRow)
    {
        throw std::invalid_argument("Float32 neighborhood row preparer is empty.");
    }

    const int stripeCount = boundedFloat32NeighborhoodTaskCount(view.height);
    const int activeWorkers = std::min(params.grantedCpuPermits, stripeCount);
    if (activeWorkers == 1)
    {
        // 나누지 않으면 stripe 경계에서 앞 단계 줄을 다시 계산하지 않는다.
        return NeighborhoodRowPipeline(view, params, prepareRow).process(0, view.height);
    }

    std::atomic<int> nextStripe{0};
    std::atomic<bool> failed{false};
    std::mutex errorMutex;
    std::exception_ptr firstError;

    const auto processNextStripes = [&] {
        try
        {
            NeighborhoodRowPipeline pipeline(view, params, prepareRow);
            while (!failed.load(std::memory_order_relaxed))
            {
                const int stripe = nextStripe.fetch_add(1, std::memory_order_relaxed);
                if (stripe >= stripeCount)
                {
                    return;
                }

                const int firstRow = stripe * StripeRowCount;
                if (!pipeline.process(firstRow, std::min(view.height, firstRow + StripeRowCount)))
                {
                    failed.store(true, std::memory_order_relaxed);
                }
            }
        }
        catch (...)
        {
            {
                const std::lock_guard lock(errorMutex);
                if (firstError == nullptr)
                {
                    firstError = std::current_exception();
                }
            }
            failed.store(true, std::memory_order_relaxed);
        }
    };

    {
        std::vector<std::jthread> workers;
        workers.reserve(static_cast<std::size_t>(activeWorkers));
        for (int worker = 0; worker < activeWorkers; ++worker)
        {
            workers.emplace_back(processNextStripes);
        }
    }

    if (firstError != nullptr)
    {
        std::rethrow_exception(firstError);
    }
    return !failed.load(std::memory_order_relaxed);
}

}  // namespace flexraw::core::develop
