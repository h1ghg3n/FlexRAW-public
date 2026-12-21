#include "bayer_demosaic.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <memory>
#include <vector>

// Plane row끼리는 겹치지 않지만 compiler가 이를 증명하지 못하므로 vector화를 허용한다.
#if defined(_MSC_VER)
#define FLEXRAW_INDEPENDENT_LOOP __pragma(loop(ivdep))
#else
#define FLEXRAW_INDEPENDENT_LOOP _Pragma("GCC ivdep")
#endif

namespace flexraw::core::raw
{
namespace
{

constexpr int Padding = 10;
constexpr int TileCore = 172;
constexpr int TileSize = TileCore + 2 * Padding;

// sqrt encoding은 shot noise 크기를 밝기와 무관하게 만들어 방향 판단 기준을 하나로 유지한다.
constexpr float EncodingScale = 256.0F;
constexpr float MaximumEncoded = 65535.5F;

constexpr int NoiseTileInterval = 4;
constexpr int NoiseSampleInterval = 4;
constexpr std::size_t NoiseQuantileDivisor = 5;
constexpr float NoiseSampleMinimum = 1500.0F;
constexpr float NoiseSampleMaximum = 64000.0F;
constexpr float NoiseShrinkStrength = 0.7F;
constexpr float NoiseActivityCap = 1.5F;
constexpr float OvershootGuardStrength = 2.0F;

using Row = float[TileSize];

struct Plane
{
    alignas(64) float rows[TileSize][TileSize];
};

struct Workspace
{
    Plane encoded;
    Plane horizontalDifference;
    Plane verticalDifference;
    Plane horizontalActivity;
    Plane verticalActivity;
    Plane horizontalWeight;
    Plane verticalWeight;
    Plane residual;
    Plane smallerActivity;
    Plane greenCorrection;
    Plane green;
    // 최종 green-red, green-blue 차이를 담기 전까지 앞 단계의 임시 row로도 사용한다.
    Plane redDifference;
    Plane blueDifference;
    alignas(64) Row parityMask[2];
    alignas(64) Row outputRed;
    alignas(64) Row outputBlue;
    alignas(64) Row greenSiteScale;
    alignas(64) std::int32_t linear[3][TileSize];
};

// 목적: image 바깥 좌표를 color 배치가 유지되는 안쪽 좌표로 반사
// 입력: index: tile padding을 포함한 좌표, size: image 축 길이
// 출력: [0, size) 좌표
[[nodiscard]] int mirrorIndex(const int index, const int size) noexcept
{
    const int mirrored = index < 0 ? -index : (index >= size ? 2 * (size - 1) - index : index);
    return std::clamp(mirrored, 0, size - 1);
}

// 목적: 한 color의 encoded row를 16-bit linear 값으로 변환
// 입력: encoded: tile row, end: 변환할 마지막 column의 다음 위치
// 출력: linear의 유효 구간 갱신
void decodeRow(const float* encoded, const int end, std::int32_t* linear) noexcept
{
    FLEXRAW_INDEPENDENT_LOOP
    for (int x = Padding; x < end; ++x)
    {
        const float value = std::min(std::max(encoded[x], 0.0F), MaximumEncoded);
        linear[x] = static_cast<std::int32_t>(value * value * (1.0F / (EncodingScale * EncodingScale)) + 0.5F);
    }
}

class BayerTileProcessor final
{
public:
    // 목적: 한 image의 tile들을 같은 workspace로 처리할 상태 준비
    // 입력: mosaic: pixel별 sensor 기록값, width/height: image 크기, pattern: color 배치
    // 출력: noise 수준이 0인 processor
    BayerTileProcessor(const std::uint16_t* mosaic, const int width, const int height, const BayerPattern& pattern)
        : m_mosaic(mosaic),
          m_width(width),
          m_height(height),
          m_pattern(pattern),
          m_greenParity(pattern.channels[0][0] == BayerChannel::Green ? 0 : 1),
          m_redOnEvenRows(pattern.channels[0][0] == BayerChannel::Red || pattern.channels[0][1] == BayerChannel::Red),
          m_workspace(std::make_unique<Workspace>())
    {
        for (int x = 0; x < TileSize; ++x)
        {
            m_workspace->parityMask[0][x] = x % 2 == 0 ? 1.0F : 0.0F;
            m_workspace->parityMask[1][x] = x % 2 == 0 ? 0.0F : 1.0F;
        }
    }

    // 목적: image 전체에 흩어진 tile의 변화량 하위 분위수로 noise 수준 추정
    // 입력: 없음
    // 출력: 이후 reconstructTile이 사용할 noise 수준 갱신
    void estimateNoise()
    {
        std::vector<float> samples;
        for (int top = 0; top < m_height; top += NoiseTileInterval * TileCore)
        {
            for (int left = 0; left < m_width; left += NoiseTileInterval * TileCore)
            {
                prepareTile(top, left);
                appendNoiseSamples(samples);
            }
        }
        if (samples.empty())
        {
            return;
        }
        const auto quantile = samples.begin() + static_cast<std::ptrdiff_t>(samples.size() / NoiseQuantileDivisor);
        std::nth_element(samples.begin(), quantile, samples.end());
        m_noiseLevel = *quantile;
    }

    // 목적: 한 tile의 세 color를 복원해 image에 기록
    // 입력: top/left: padding을 제외한 tile 시작 좌표
    // 출력: image의 해당 tile 영역 갱신
    void reconstructTile(const int top, const int left, std::uint16_t (*image)[4])
    {
        prepareTile(top, left);
        blendDirections();
        refineGreen();
        interpolateOppositeColor();
        writeTile(top, left, image);
    }

private:
    // 목적: row에서 green이 기록된 column을 1로 표시한 mask 반환
    // 입력: y: tile row
    // 출력: TileSize 길이의 0/1 row
    [[nodiscard]] const float* greenMask(const int y) const noexcept
    {
        return m_workspace->parityMask[(y + m_greenParity) % 2];
    }

    // 목적: row에서 red 또는 blue가 기록된 column을 1로 표시한 mask 반환
    // 입력: y: tile row
    // 출력: TileSize 길이의 0/1 row
    [[nodiscard]] const float* chromaMask(const int y) const noexcept
    {
        return m_workspace->parityMask[(y + m_greenParity + 1) % 2];
    }

    // 목적: noise 추정과 복원이 공유하는 앞 단계 실행
    // 입력: top/left: padding을 제외한 tile 시작 좌표
    // 출력: encoded, 방향별 색 차이와 세로로 합친 변화량 갱신
    void prepareTile(const int top, const int left) noexcept
    {
        loadTile(top, left);
        estimateDifferences();
        accumulateActivity();
    }

    // 목적: mirror padding을 포함한 sensor 값을 sqrt encoding으로 읽기
    // 입력: top/left: padding을 제외한 tile 시작 좌표
    // 출력: workspace encoded 갱신
    void loadTile(const int top, const int left) noexcept
    {
        const int firstColumn = left - Padding;
        const bool insideRow = firstColumn >= 0 && firstColumn + TileSize <= m_width;
        for (int y = 0; y < TileSize; ++y)
        {
            const std::uint16_t* source =
                m_mosaic + static_cast<std::size_t>(mirrorIndex(top + y - Padding, m_height)) * m_width;
            float* encoded = m_workspace->encoded.rows[y];
            if (insideRow)
            {
                const std::uint16_t* first = source + firstColumn;
                for (int x = 0; x < TileSize; ++x)
                {
                    encoded[x] = static_cast<float>(static_cast<int>(first[x]));
                }
            }
            else
            {
                for (int x = 0; x < TileSize; ++x)
                {
                    encoded[x] = static_cast<float>(static_cast<int>(source[mirrorIndex(firstColumn + x, m_width)]));
                }
            }
            for (int x = 0; x < TileSize; ++x)
            {
                encoded[x] = std::sqrt(encoded[x]) * EncodingScale;
            }
        }
    }

    // 목적: 가로와 세로 각각에서 green과 기록된 red/blue의 차이 추정
    // 입력: workspace encoded
    // 출력: horizontalDifference와 verticalDifference 갱신
    void estimateDifferences() noexcept
    {
        Workspace& w = *m_workspace;
        for (int y = 2; y < TileSize - 2; ++y)
        {
            const float* center = w.encoded.rows[y];
            const float* up = w.encoded.rows[y - 1];
            const float* down = w.encoded.rows[y + 1];
            const float* up2 = w.encoded.rows[y - 2];
            const float* down2 = w.encoded.rows[y + 2];
            const float* green = greenMask(y);
            float* horizontal = w.horizontalDifference.rows[y];
            float* vertical = w.verticalDifference.rows[y];
            for (int x = 2; x < TileSize - 2; ++x)
            {
                // Green 위치에서는 이웃이 red/blue이므로 부호를 뒤집어 항상 green - chroma가 되게 한다.
                const float scale = 0.25F - 0.5F * green[x];
                horizontal[x] =
                    scale * (2 * (center[x - 1] + center[x + 1] - center[x]) - center[x - 2] - center[x + 2]);
                vertical[x] = scale * (2 * (up[x] + down[x] - center[x]) - up2[x] - down2[x]);
            }
        }
    }

    // 목적: 방향별 색 차이의 변화량을 세로 5 pixel로 합산
    // 입력: horizontalDifference와 verticalDifference
    // 출력: horizontalActivity와 verticalActivity 갱신; 가로 합산은 사용할 때 수행
    void accumulateActivity() noexcept
    {
        Workspace& w = *m_workspace;
        for (int y = 3; y < TileSize - 3; ++y)
        {
            const float* horizontal = w.horizontalDifference.rows[y];
            const float* up = w.verticalDifference.rows[y - 1];
            const float* down = w.verticalDifference.rows[y + 1];
            float* horizontalChange = w.redDifference.rows[y];
            float* verticalChange = w.blueDifference.rows[y];
            for (int x = 3; x < TileSize - 3; ++x)
            {
                horizontalChange[x] = std::fabs(horizontal[x - 1] - horizontal[x + 1]);
                verticalChange[x] = std::fabs(up[x] - down[x]);
            }
        }
        for (int y = 5; y < TileSize - 5; ++y)
        {
            sumFiveRows(w.redDifference, y, 3, w.horizontalActivity.rows[y]);
            sumFiveRows(w.blueDifference, y, 3, w.verticalActivity.rows[y]);
        }
    }

    // 목적: 같은 column의 위아래 다섯 값을 합산
    // 입력: source: 원본 plane, y: 가운데 row, margin: 제외할 좌우 폭
    // 출력: sum row의 유효 구간 갱신
    static void sumFiveRows(const Plane& source, const int y, const int margin, float* sum) noexcept
    {
        const float* a = source.rows[y - 2];
        const float* b = source.rows[y - 1];
        const float* c = source.rows[y];
        const float* d = source.rows[y + 1];
        const float* e = source.rows[y + 2];
        FLEXRAW_INDEPENDENT_LOOP
        for (int x = margin; x < TileSize - margin; ++x)
        {
            sum[x] = a[x] + b[x] + c[x] + d[x] + e[x];
        }
    }

    // 목적: 같은 row의 좌우 다섯 값을 합산
    // 입력: values: 세로 합산이 끝난 row, x: 가운데 column
    // 출력: 5x5 영역의 합
    [[nodiscard]] static float sumFiveColumns(const float* values, const int x) noexcept
    {
        return values[x - 2] + values[x - 1] + values[x] + values[x + 1] + values[x + 2];
    }

    // 목적: 지나치게 어둡거나 포화되지 않은 위치의 작은 방향 변화량 수집
    // 입력: samples: image 전체에서 공유하는 표본
    // 출력: 현재 tile의 표본 추가
    void appendNoiseSamples(std::vector<float>& samples) const
    {
        const Workspace& w = *m_workspace;
        for (int y = Padding; y < TileSize - Padding; y += NoiseSampleInterval)
        {
            for (int x = Padding; x < TileSize - Padding; x += NoiseSampleInterval)
            {
                const float value = w.encoded.rows[y][x];
                if (value > NoiseSampleMinimum && value < NoiseSampleMaximum)
                {
                    samples.push_back(std::min(sumFiveColumns(w.horizontalActivity.rows[y], x),
                                               sumFiveColumns(w.verticalActivity.rows[y], x)));
                }
            }
        }
    }

    // 목적: 변화량이 작은 방향에 큰 비중을 두고 두 방향의 색 차이를 혼합
    // 입력: 방향별 색 차이와 변화량
    // 출력: 방향 weight, greenCorrection, smallerActivity와 이웃 평균 대비 residual 갱신
    void blendDirections() noexcept
    {
        Workspace& w = *m_workspace;
        for (int y = 5; y < TileSize - 5; ++y)
        {
            const float* horizontalSum = w.horizontalActivity.rows[y];
            const float* verticalSum = w.verticalActivity.rows[y];
            const float* center = w.encoded.rows[y];
            const float* up = w.encoded.rows[y - 1];
            const float* down = w.encoded.rows[y + 1];
            const float* horizontal = w.horizontalDifference.rows[y];
            const float* vertical = w.verticalDifference.rows[y];
            const float* verticalUp = w.verticalDifference.rows[y - 1];
            const float* verticalDown = w.verticalDifference.rows[y + 1];
            const float* chroma = chromaMask(y);
            float* horizontalWeight = w.horizontalWeight.rows[y];
            float* verticalWeight = w.verticalWeight.rows[y];
            float* correction = w.greenCorrection.rows[y];
            float* residual = w.residual.rows[y];
            float* smaller = w.smallerActivity.rows[y];

            // 한 loop로 합치면 동시에 읽는 row가 많아 MSVC가 vector화하지 않는다.
            FLEXRAW_INDEPENDENT_LOOP
            for (int x = 5; x < TileSize - 5; ++x)
            {
                horizontalWeight[x] = sumFiveColumns(horizontalSum, x) + 1.0F;
                verticalWeight[x] = sumFiveColumns(verticalSum, x) + 1.0F;
            }
            FLEXRAW_INDEPENDENT_LOOP
            for (int x = 5; x < TileSize - 5; ++x)
            {
                smaller[x] = horizontalWeight[x] < verticalWeight[x] ? horizontalWeight[x] : verticalWeight[x];
            }
            FLEXRAW_INDEPENDENT_LOOP
            for (int x = 5; x < TileSize - 5; ++x)
            {
                horizontalWeight[x] = 1.0F / (horizontalWeight[x] * horizontalWeight[x]);
                verticalWeight[x] = 1.0F / (verticalWeight[x] * verticalWeight[x]);
            }
            FLEXRAW_INDEPENDENT_LOOP
            for (int x = 5; x < TileSize - 5; ++x)
            {
                const float horizontalMean = 0.5F * horizontal[x] + 0.25F * (horizontal[x - 1] + horizontal[x + 1]);
                const float verticalMean = 0.5F * vertical[x] + 0.25F * (verticalUp[x] + verticalDown[x]);
                correction[x] = (horizontalWeight[x] * horizontalMean + verticalWeight[x] * verticalMean) /
                                (horizontalWeight[x] + verticalWeight[x]);
            }
            FLEXRAW_INDEPENDENT_LOOP
            for (int x = 5; x < TileSize - 5; ++x)
            {
                const float neighbourMean = 0.25F * (up[x] + down[x] + center[x - 1] + center[x + 1]);
                residual[x] = chroma[x] * std::fabs(center[x] + correction[x] - neighbourMean);
            }
        }
    }

    // 목적: noise로 보이는 보정은 줄이고 두 방향이 모두 불확실한 위치의 overshoot를 제한
    // 입력: greenCorrection, residual, smallerActivity와 image noise 수준
    // 출력: greenCorrection과 green 갱신; green 기록 위치의 보정은 0
    void refineGreen() noexcept
    {
        Workspace& w = *m_workspace;
        const float activityLimit = NoiseActivityCap * m_noiseLevel + 1.0F;
        for (int y = 7; y < TileSize - 7; ++y)
        {
            const float* center = w.encoded.rows[y];
            const float* up = w.encoded.rows[y - 1];
            const float* down = w.encoded.rows[y + 1];
            const float* smaller = w.smallerActivity.rows[y];
            const float* chroma = chromaMask(y);
            float* correction = w.greenCorrection.rows[y];
            float* green = w.green.rows[y];
            float* residualSum = w.redDifference.rows[y];
            float* guard = w.blueDifference.rows[y];

            sumFiveRows(w.residual, y, 5, residualSum);
            FLEXRAW_INDEPENDENT_LOOP
            for (int x = 7; x < TileSize - 7; ++x)
            {
                const float detail = sumFiveColumns(residualSum, x) + 1.0F;
                const float noise = NoiseShrinkStrength * (smaller[x] < activityLimit ? smaller[x] : activityLimit);
                const float detail2 = detail * detail;
                const float noise2 = noise * noise;
                const float detail4 = detail2 * detail2;
                const float keep = detail4 / (detail4 + noise2 * noise2);
                const float mean = 0.25F * (up[x] + down[x] + center[x - 1] + center[x + 1]) - center[x];
                correction[x] = mean + keep * (correction[x] - mean);

                const float uncertainty = smaller[x] - 1.0F;
                const float tolerance = OvershootGuardStrength * detail;
                const float uncertainty2 = uncertainty * uncertainty;
                const float tolerance2 = tolerance * tolerance;
                const float uncertainty4 = uncertainty2 * uncertainty2;
                guard[x] = uncertainty4 / (uncertainty4 + tolerance2 * tolerance2);
            }
            FLEXRAW_INDEPENDENT_LOOP
            for (int x = 7; x < TileSize - 7; ++x)
            {
                const float left = center[x - 1];
                const float right = center[x + 1];
                const float verticalLow = up[x] < down[x] ? up[x] : down[x];
                const float verticalHigh = up[x] < down[x] ? down[x] : up[x];
                const float horizontalLow = left < right ? left : right;
                const float horizontalHigh = left < right ? right : left;
                const float low = verticalLow < horizontalLow ? verticalLow : horizontalLow;
                const float high = verticalHigh > horizontalHigh ? verticalHigh : horizontalHigh;
                const float value = center[x] + correction[x];
                const float raised = value < low ? low : value;
                const float limited = raised > high ? high : raised;
                const float refined = chroma[x] * (correction[x] + guard[x] * (limited - value));
                correction[x] = refined;
                green[x] = center[x] + refined;
            }
        }
    }

    // 목적: red 위치의 blue 차이와 blue 위치의 red 차이를 대각선 네 이웃에서 복원
    // 입력: greenCorrection과 green
    // 출력: red/blue 기록 위치의 redDifference와 blueDifference 갱신
    void interpolateOppositeColor() noexcept
    {
        // 여덟 weight를 곱해도 float 범위 안에 있도록 미리 줄인다. 같은 배율이므로 결과 비율은 바뀌지 않는다.
        constexpr float WeightScale = 1.0F / 1024.0F;
        Workspace& w = *m_workspace;
        for (int y = 8; y < TileSize - 8; ++y)
        {
            const bool redRow = (y % 2 == 0) == m_redOnEvenRows;
            float* recorded = (redRow ? w.redDifference : w.blueDifference).rows[y];
            float* opposite = (redRow ? w.blueDifference : w.redDifference).rows[y];
            const float* correctionUp = w.greenCorrection.rows[y - 1];
            const float* correctionDown = w.greenCorrection.rows[y + 1];
            const float* correction = w.greenCorrection.rows[y];
            const float* greenUp = w.green.rows[y - 1];
            const float* greenDown = w.green.rows[y + 1];
            const float* green = w.green.rows[y];
            FLEXRAW_INDEPENDENT_LOOP
            for (int x = 8; x < TileSize - 8; ++x)
            {
                const float upLeft = correctionUp[x - 1];
                const float upRight = correctionUp[x + 1];
                const float downLeft = correctionDown[x - 1];
                const float downRight = correctionDown[x + 1];
                const float fallingChange = std::fabs(upLeft - downRight) + 1.0F;
                const float risingChange = std::fabs(upRight - downLeft) + 1.0F;
                const float a = WeightScale * (fallingChange + std::fabs(green[x] - greenUp[x - 1]));
                const float d = WeightScale * (fallingChange + std::fabs(green[x] - greenDown[x + 1]));
                const float b = WeightScale * (risingChange + std::fabs(green[x] - greenUp[x + 1]));
                const float c = WeightScale * (risingChange + std::fabs(green[x] - greenDown[x - 1]));
                const float a2 = a * a;
                const float b2 = b * b;
                const float c2 = c * c;
                const float d2 = d * d;
                const float falling = a2 * d2;
                const float rising = b2 * c2;
                recorded[x] = correction[x];
                opposite[x] = ((upLeft * d2 + downRight * a2) * rising + (upRight * c2 + downLeft * b2) * falling) /
                              ((d2 + a2) * rising + (c2 + b2) * falling);
            }
        }
    }

    // 목적: green 위치의 red/blue까지 채운 row를 encoded 값으로 계산
    // 입력: difference: green-red 또는 green-blue plane, y: tile row, end: 마지막 column의 다음 위치
    // 출력: output의 유효 구간 갱신
    void reconstructChromaRow(const Plane& difference, const int y, const int end, float* output) const noexcept
    {
        const Workspace& w = *m_workspace;
        const float* current = difference.rows[y];
        const float* up = difference.rows[y - 1];
        const float* down = difference.rows[y + 1];
        const float* green = w.green.rows[y];
        const float* mask = greenMask(y);
        const float* scale = w.greenSiteScale;
        const float* upWeight = w.verticalWeight.rows[y - 1];
        const float* downWeight = w.verticalWeight.rows[y + 1];
        const float* sideWeight = w.horizontalWeight.rows[y];
        FLEXRAW_INDEPENDENT_LOOP
        for (int x = Padding; x < end; ++x)
        {
            output[x] =
                green[x] - ((1.0F - mask[x]) * current[x] +
                            scale[x] * (upWeight[x] * up[x] + downWeight[x] * down[x] +
                                        sideWeight[x - 1] * current[x - 1] + sideWeight[x + 1] * current[x + 1]));
        }
    }

    // 목적: 복원한 tile을 linear 16-bit로 기록하고 sensor 기록값은 원본으로 되돌림
    // 입력: top/left: padding을 제외한 tile 시작 좌표
    // 출력: image의 tile 영역 갱신
    void writeTile(const int top, const int left, std::uint16_t (*image)[4]) noexcept
    {
        Workspace& w = *m_workspace;
        const int rows = std::min(TileCore, m_height - top);
        const int columns = std::min(TileCore, m_width - left);
        const int end = Padding + columns;
        for (int y = Padding; y < Padding + rows; ++y)
        {
            const float* mask = greenMask(y);
            const float* upWeight = w.verticalWeight.rows[y - 1];
            const float* downWeight = w.verticalWeight.rows[y + 1];
            const float* sideWeight = w.horizontalWeight.rows[y];
            float* scale = w.greenSiteScale;
            FLEXRAW_INDEPENDENT_LOOP
            for (int x = Padding; x < end; ++x)
            {
                scale[x] = mask[x] / (upWeight[x] + downWeight[x] + sideWeight[x - 1] + sideWeight[x + 1]);
            }
            reconstructChromaRow(w.redDifference, y, end, w.outputRed);
            reconstructChromaRow(w.blueDifference, y, end, w.outputBlue);
            decodeRow(w.outputRed, end, w.linear[0]);
            decodeRow(w.green.rows[y], end, w.linear[1]);
            decodeRow(w.outputBlue, end, w.linear[2]);

            const int imageRow = top + y - Padding;
            const std::size_t offset = static_cast<std::size_t>(imageRow) * m_width + left;
            std::uint16_t(*pixels)[4] = image + offset;
            const std::uint16_t* recorded = m_mosaic + offset;
            // TileCore가 짝수라 tile 안의 column parity는 image와 같다.
            const auto& channels = m_pattern.channels[imageRow % 2];
            const auto even = static_cast<std::size_t>(channels[0]);
            const auto odd = static_cast<std::size_t>(channels[1]);
            for (int x = 0; x < columns; ++x)
            {
                pixels[x][0] = static_cast<std::uint16_t>(w.linear[0][x + Padding]);
                pixels[x][1] = static_cast<std::uint16_t>(w.linear[1][x + Padding]);
                pixels[x][2] = static_cast<std::uint16_t>(w.linear[2][x + Padding]);
                pixels[x][x % 2 == 0 ? even : odd] = recorded[x];
            }
        }
    }

    const std::uint16_t* m_mosaic;
    int m_width;
    int m_height;
    BayerPattern m_pattern;
    int m_greenParity;
    bool m_redOnEvenRows;
    float m_noiseLevel{0.0F};
    std::unique_ptr<Workspace> m_workspace;
};

static_assert(TileCore % 2 == 0 && Padding % 2 == 0);
static_assert(MinimumBayerDemosaicDimension > Padding);

}  // namespace

std::optional<BayerPattern> bayerPatternFromFilters(const std::uint32_t filters, const int colorCount) noexcept
{
    if (colorCount != 3)
    {
        return std::nullopt;
    }
    // Mask는 8 row를 기술하므로 2 row마다 같아야 2x2 배치다.
    const std::uint32_t unit = filters & 0xFFU;
    if (filters != unit * 0x01010101U)
    {
        return std::nullopt;
    }

    const std::array<std::uint32_t, 4> colors{unit & 3U, (unit >> 2U) & 3U, (unit >> 4U) & 3U, (unit >> 6U) & 3U};
    const auto isChromaPair = [](const std::uint32_t first, const std::uint32_t second) {
        return (first == 0U && second == 2U) || (first == 2U && second == 0U);
    };
    const bool greenOnMainDiagonal = colors[0] == 1U && colors[3] == 1U && isChromaPair(colors[1], colors[2]);
    const bool greenOnOtherDiagonal = colors[1] == 1U && colors[2] == 1U && isChromaPair(colors[0], colors[3]);
    if (!greenOnMainDiagonal && !greenOnOtherDiagonal)
    {
        return std::nullopt;
    }
    return BayerPattern{{{{static_cast<BayerChannel>(colors[0]), static_cast<BayerChannel>(colors[1])},
                          {static_cast<BayerChannel>(colors[2]), static_cast<BayerChannel>(colors[3])}}}};
}

void demosaicBayer(std::uint16_t (*image)[4], const int width, const int height, const BayerPattern& pattern)
{
    // Tile padding이 이웃 tile의 sensor 값을 읽으므로 image를 덮어쓰기 전에 기록값만 따로 보관한다.
    const auto mosaic = std::make_unique_for_overwrite<std::uint16_t[]>(static_cast<std::size_t>(width) * height);
    for (int y = 0; y < height; ++y)
    {
        const std::size_t offset = static_cast<std::size_t>(y) * width;
        const auto even = static_cast<std::size_t>(pattern.channels[y % 2][0]);
        const auto odd = static_cast<std::size_t>(pattern.channels[y % 2][1]);
        for (int x = 0; x < width; ++x)
        {
            mosaic[offset + x] = image[offset + x][x % 2 == 0 ? even : odd];
        }
    }

    BayerTileProcessor processor(mosaic.get(), width, height, pattern);
    processor.estimateNoise();
    for (int top = 0; top < height; top += TileCore)
    {
        for (int left = 0; left < width; left += TileCore)
        {
            processor.reconstructTile(top, left, image);
        }
    }
}

}  // namespace flexraw::core::raw
