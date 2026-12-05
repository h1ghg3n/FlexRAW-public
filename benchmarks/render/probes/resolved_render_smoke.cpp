#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <optional>
#include <string>

#include <QByteArray>
#include <QCommandLineOption>
#include <QCommandLineParser>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QImageReader>
#include <QString>
#include <QStringList>
#include <QTextStream>

#include "current_process_memory_probe.h"
#include "export.h"
#include "local_render_executor.h"
#include "measurement_csv.h"
#include "normalized_crop.h"
#include "representative_develop_profile.h"
#include "resolved_render_pipeline.h"
#include "stage_timer.h"

namespace
{

constexpr qsizetype HashChunkBytes = 1024 * 1024;
constexpr int ReceiptSchemaVersion = 2;

// 목적: command-line profile ID를 bounded smoke용 DevelopParams로 변환
// 입력: profileId: base-v1, point-v1 또는 representative-v1
// 출력: 지원 profile의 parameter 또는 알 수 없는 ID이면 nullopt
[[nodiscard]] std::optional<flexraw::core::types::DevelopParams> parseProfile(const QString& profileId)
{
    if (profileId == QStringLiteral("base-v1"))
    {
        return flexraw::core::types::DevelopParams{};
    }

    flexraw::core::types::DevelopParams params = flexraw::benchmarks::render::makeRepresentativeDevelopParams();
    if (profileId == QStringLiteral("point-v1"))
    {
        params.luminanceNoiseReduction = 0.0F;
        params.colorNoiseReduction = 0.0F;
        params.clarity = 0.0F;
        params.sharpeningAmount = 0.0F;
        return params;
    }
    if (profileId == QString::fromLatin1(flexraw::benchmarks::render::RepresentativeDevelopProfileId))
    {
        return params;
    }
    return std::nullopt;
}

// 목적: comma-separated normalized crop을 project-owned crop value로 해석
// 입력: value: left,top,right,bottom 순서의 normalized edge
// 출력: 유효한 crop이면 값, 형식 또는 범위가 잘못됐으면 nullopt
[[nodiscard]] std::optional<flexraw::core::types::NormalizedCrop> parseCrop(const QString& value)
{
    const QStringList fields = value.split(QLatin1Char(','));
    if (fields.size() != 4)
    {
        return std::nullopt;
    }

    flexraw::core::types::NormalizedCrop crop;
    bool leftOk = false;
    bool topOk = false;
    bool rightOk = false;
    bool bottomOk = false;
    crop.left = fields[0].toDouble(&leftOk);
    crop.top = fields[1].toDouble(&topOk);
    crop.right = fields[2].toDouble(&rightOk);
    crop.bottom = fields[3].toDouble(&bottomOk);
    if (!leftOk || !topOk || !rightOk || !bottomOk || !flexraw::core::types::isValidNormalizedCrop(crop))
    {
        return std::nullopt;
    }
    return crop;
}

// 목적: command-line right-angle rotation ID를 project-owned rotation 값으로 변환
// 입력: value: none, cw90, 180 또는 ccw90
// 출력: 지원 rotation이면 값, 알 수 없는 ID이면 nullopt
[[nodiscard]] std::optional<flexraw::core::types::RightAngleRotation> parseRotation(const QString& value)
{
    using flexraw::core::types::RightAngleRotation;
    if (value == QStringLiteral("none"))
    {
        return RightAngleRotation::None;
    }
    if (value == QStringLiteral("cw90"))
    {
        return RightAngleRotation::Clockwise90;
    }
    if (value == QStringLiteral("180"))
    {
        return RightAngleRotation::Rotate180;
    }
    if (value == QStringLiteral("ccw90"))
    {
        return RightAngleRotation::CounterClockwise90;
    }
    return std::nullopt;
}

// 목적: QString을 CSV record와 stderr에 보존할 UTF-8 standard string으로 변환
// 입력: value: 변환할 Qt text
// 출력: UTF-8 byte sequence
[[nodiscard]] std::string toUtf8(const QString& value)
{
    const QByteArray bytes = value.toUtf8();
    return {bytes.constData(), static_cast<std::size_t>(bytes.size())};
}

// 목적: artifact file의 SHA-256 identity 계산
// 입력: path: hash를 계산할 file, error: 실패 진단 수신 문자열
// 출력: lowercase hexadecimal SHA-256 또는 실패 시 nullopt
[[nodiscard]] std::optional<QByteArray> sha256File(const QString& path, QString& error)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
    {
        error = QCoreApplication::translate("ResolvedRenderSmoke", "Unable to open artifact for hashing: %1")
                    .arg(file.errorString());
        return std::nullopt;
    }

    QCryptographicHash hash(QCryptographicHash::Sha256);
    while (!file.atEnd())
    {
        const QByteArray chunk = file.read(HashChunkBytes);
        if (chunk.isEmpty() && file.error() != QFileDevice::NoError)
        {
            error = QCoreApplication::translate("ResolvedRenderSmoke", "Unable to read artifact for hashing: %1")
                        .arg(file.errorString());
            return std::nullopt;
        }
        hash.addData(chunk);
    }
    return hash.result().toHex();
}

// 목적: decoded artifact의 alpha를 제외한 logical RGB byte identity 계산
// 입력: image: RGBA8888로 정규화할 image, error: 실패 진단 수신 문자열
// 출력: row-major RGB SHA-256 또는 변환 실패 시 nullopt
[[nodiscard]] std::optional<QByteArray> sha256RgbPixels(const QImage& image, QString& error)
{
    const QImage rgba = image.convertToFormat(QImage::Format_RGBA8888);
    if (rgba.isNull())
    {
        error = QCoreApplication::translate("ResolvedRenderSmoke", "Unable to normalize artifact to RGBA8.");
        return std::nullopt;
    }

    QCryptographicHash hash(QCryptographicHash::Sha256);
    QByteArray rgbRow(static_cast<qsizetype>(rgba.width()) * 3, Qt::Uninitialized);
    for (int row = 0; row < rgba.height(); ++row)
    {
        const auto* source = rgba.constScanLine(row);
        auto* destination = reinterpret_cast<std::uint8_t*>(rgbRow.data());
        for (int column = 0; column < rgba.width(); ++column)
        {
            const std::size_t sourceOffset = static_cast<std::size_t>(column) * 4;
            const std::size_t destinationOffset = static_cast<std::size_t>(column) * 3;
            destination[destinationOffset] = source[sourceOffset];
            destination[destinationOffset + 1] = source[sourceOffset + 1];
            destination[destinationOffset + 2] = source[sourceOffset + 2];
        }
        hash.addData(rgbRow);
    }
    return hash.result().toHex();
}

// 목적: CSV text field를 RFC 4180 quoted field로 변환
// 입력: value: 기록할 text
// 출력: quote escaping된 CSV field
[[nodiscard]] QString csvField(QString value)
{
    value.replace(QLatin1Char('"'), QStringLiteral("\"\""));
    return QStringLiteral("\"") + value + QStringLiteral("\"");
}

// 목적: profile/crop과 lossless artifact identity를 별도 receipt CSV로 보존
// 입력: path와 invocation identity, decoded artifact, artifact hash와 RGB hash
// 출력: receipt 저장 성공 여부
[[nodiscard]] bool writeReceipt(const QString& path,
                                const QString& runId,
                                const QString& target,
                                const QString& sourceLabel,
                                const QString& profileId,
                                const QString& cropValue,
                                const QString& rotationValue,
                                const QString& outputProfileId,
                                const QImage& decoded,
                                const QByteArray& artifactHash,
                                const QByteArray& rgbHash)
{
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text))
    {
        std::cerr << toUtf8(QCoreApplication::translate("ResolvedRenderSmoke", "Unable to write receipt: %1")
                                .arg(file.errorString()))
                  << '\n';
        return false;
    }

    QTextStream output(&file);
    output << "schema_version,run_id,target,source,develop_profile,crop,rotation,output_profile,width,height,"
              "artifact_sha256,rgb_sha256\n";
    output << ReceiptSchemaVersion << ',' << csvField(runId) << ',' << csvField(target) << ',' << csvField(sourceLabel)
           << ',' << csvField(profileId) << ',' << csvField(cropValue) << ',' << csvField(rotationValue) << ','
           << csvField(outputProfileId) << ',' << decoded.width() << ',' << decoded.height() << ',' << artifactHash
           << ',' << rgbHash << '\n';
    return output.status() == QTextStream::Ok;
}

// 목적: RAW fixture 없이 smoke option parser의 bounded profile/crop 계약 검증
// 입력: 없음
// 출력: parser 계약이 유지되면 true
[[nodiscard]] bool runSelfTest()
{
    return parseProfile(QStringLiteral("base-v1")).has_value() &&
           parseProfile(QStringLiteral("point-v1")).has_value() &&
           parseProfile(QStringLiteral("representative-v1")).has_value() &&
           !parseProfile(QStringLiteral("unknown")).has_value() &&
           parseCrop(QStringLiteral("0.1,0.2,0.9,0.8")).has_value() &&
           !parseCrop(QStringLiteral("0.9,0.2,0.1,0.8")).has_value() &&
           !parseCrop(QStringLiteral("0,0,1")).has_value() && parseRotation(QStringLiteral("none")).has_value() &&
           parseRotation(QStringLiteral("cw90")).has_value() && parseRotation(QStringLiteral("180")).has_value() &&
           parseRotation(QStringLiteral("ccw90")).has_value() &&
           !parseRotation(QStringLiteral("clockwise")).has_value();
}

// 목적: Desktop Product의 실제 RAW export entry를 동일 probe의 artifact/result로 투영
// 입력: request: fixed recipe/output option, cancellation: caller 소유 협력 취소 token
// 출력: Product export 결과와 total만 계측한 stats; 내부 stage 시간은 미계측
[[nodiscard]] flexraw::core::render::ResolvedRenderPipelineResult executeDesktopProductExport(
    const flexraw::core::render::ResolvedRenderRequest& request,
    const flexraw::core::types::CancellationToken& cancellation)
{
    const flexraw::core::measurement::StageTimer timer;
    const auto exported = flexraw::core::export_::writeRawImage(
        request.sourcePath, request.developParams, request.outputPath, request.outputOptions, &cancellation);
    flexraw::core::measurement::RenderStats stats{};
    stats.totalNanoseconds = timer.elapsedNanoseconds();
    if (exported.hasError())
    {
        return flexraw::core::render::ResolvedRenderPipelineResult::failure({exported.error(), stats});
    }
    return flexraw::core::render::ResolvedRenderPipelineResult::success(
        {{request.outputPath, static_cast<std::uint64_t>(QFileInfo(request.outputPath).size())}, stats});
}

// 목적: 선택한 실제 RAW export entry 1회를 실행하고 CSV 결과 출력
// 입력: application: --input, --output, --run-id, --target option이 등록될 Qt application
// 출력: 성공 0, 인자 누락 2, render 실패 3
int runSmoke(QCoreApplication& application)
{
    QCommandLineParser parser;
    parser.setApplicationDescription(QCoreApplication::translate(
        "ResolvedRenderSmoke", "Runs one resolved RAW render and writes a versioned CSV record."));
    parser.addHelpOption();

    const QCommandLineOption inputOption(
        {QStringLiteral("i"), QStringLiteral("input")},
        QCoreApplication::translate("ResolvedRenderSmoke", "RAW source path resolved on this machine."),
        QCoreApplication::translate("ResolvedRenderSmoke", "path"));
    const QCommandLineOption outputOption(
        {QStringLiteral("o"), QStringLiteral("output")},
        QCoreApplication::translate("ResolvedRenderSmoke", "JPEG output path resolved on this machine."),
        QCoreApplication::translate("ResolvedRenderSmoke", "path"));
    const QCommandLineOption runIdOption(
        QStringLiteral("run-id"),
        QCoreApplication::translate("ResolvedRenderSmoke", "Stable label for this smoke invocation."),
        QCoreApplication::translate("ResolvedRenderSmoke", "id"),
        QStringLiteral("manual-1"));
    const QCommandLineOption targetOption(
        QStringLiteral("target"),
        QCoreApplication::translate("ResolvedRenderSmoke", "Machine and architecture label recorded in CSV."),
        QCoreApplication::translate("ResolvedRenderSmoke", "name"),
        QStringLiteral("unspecified"));
    const QCommandLineOption profileOption(
        QStringLiteral("profile"),
        QCoreApplication::translate("ResolvedRenderSmoke", "Develop profile: base-v1, point-v1, or representative-v1."),
        QCoreApplication::translate("ResolvedRenderSmoke", "id"),
        QStringLiteral("base-v1"));
    const QCommandLineOption cropOption(
        QStringLiteral("crop"),
        QCoreApplication::translate("ResolvedRenderSmoke",
                                    "Normalized crop as left,top,right,bottom in oriented image space."),
        QCoreApplication::translate("ResolvedRenderSmoke", "edges"),
        QStringLiteral("0,0,1,1"));
    const QCommandLineOption rotationOption(
        QStringLiteral("rotation"),
        QCoreApplication::translate("ResolvedRenderSmoke", "User right-angle rotation: none, cw90, 180, or ccw90."),
        QCoreApplication::translate("ResolvedRenderSmoke", "id"),
        QStringLiteral("none"));
    const QCommandLineOption losslessOption(
        QStringLiteral("lossless-png"),
        QCoreApplication::translate("ResolvedRenderSmoke", "Encode a lossless sRGB PNG instead of JPEG."));
    const QCommandLineOption receiptOption(
        QStringLiteral("receipt"),
        QCoreApplication::translate("ResolvedRenderSmoke", "Write a separate lossless artifact RGB receipt CSV."),
        QCoreApplication::translate("ResolvedRenderSmoke", "path"));
    const QCommandLineOption selfTestOption(
        QStringLiteral("self-test"),
        QCoreApplication::translate("ResolvedRenderSmoke", "Validate bounded profile and crop parsing."));
    const QCommandLineOption desktopOption(
        QStringLiteral("desktop-product-export"),
        QCoreApplication::translate("ResolvedRenderSmoke", "Call the Desktop Product writeRawImage entry."));
    const QCommandLineOption desktopP3Option(
        QStringLiteral("desktop-p3-thumbnail"),
        QCoreApplication::translate("ResolvedRenderSmoke",
                                    "Use the fixed Desktop PNG Display P3/1920px/compression 9 case."));
    parser.addOptions({inputOption,
                       outputOption,
                       runIdOption,
                       targetOption,
                       profileOption,
                       cropOption,
                       rotationOption,
                       losslessOption,
                       receiptOption,
                       selfTestOption,
                       desktopOption,
                       desktopP3Option});
    parser.process(application);

    if (parser.isSet(selfTestOption))
    {
        return runSelfTest() ? 0 : 4;
    }

    if (parser.isSet(desktopP3Option) && !parser.isSet(desktopOption))
    {
        return 2;
    }

    const QString inputPath = parser.value(inputOption);
    const QString outputPath = parser.value(outputOption);
    if (inputPath.trimmed().isEmpty() || outputPath.trimmed().isEmpty())
    {
        std::cerr << toUtf8(QCoreApplication::translate("ResolvedRenderSmoke",
                                                        "Both --input and --output paths are required."))
                  << '\n';
        return 2;
    }

    const QString profileId = parser.value(profileOption);
    const QString cropValue = parser.value(cropOption);
    const QString rotationValue = parser.value(rotationOption);
    const std::optional<flexraw::core::types::DevelopParams> profile = parseProfile(profileId);
    const std::optional<flexraw::core::types::NormalizedCrop> crop = parseCrop(cropValue);
    const std::optional<flexraw::core::types::RightAngleRotation> rotation = parseRotation(rotationValue);
    if (!profile.has_value() || !crop.has_value() || !rotation.has_value())
    {
        std::cerr << toUtf8(QCoreApplication::translate(
                         "ResolvedRenderSmoke", "Unsupported --profile, --rotation, or normalized --crop value."))
                  << '\n';
        return 2;
    }
    if (!parser.value(receiptOption).isEmpty() && !parser.isSet(losslessOption))
    {
        std::cerr << toUtf8(QCoreApplication::translate("ResolvedRenderSmoke",
                                                        "--receipt requires --lossless-png for stable RGB identity."))
                  << '\n';
        return 2;
    }

    flexraw::core::render::ResolvedRenderRequest request;
    request.sourcePath = inputPath;
    request.outputPath = outputPath;
    request.developParams = *profile;
    request.developParams.crop = *crop;
    request.developParams.rightAngleRotation = *rotation;
    request.outputOptions.includeMetadata = false;
    if (parser.isSet(losslessOption))
    {
        request.outputOptions.format = flexraw::core::export_::RasterExportFormat::Png;
    }
    if (parser.isSet(desktopP3Option))
    {
        request.outputOptions.format = flexraw::core::export_::RasterExportFormat::Png;
        request.outputOptions.outputColorSpace = flexraw::core::export_::RasterOutputColorSpace::DisplayP3;
        request.outputOptions.maximumDimension = 1920;
        request.outputOptions.pngCompression = 9;
    }

    const flexraw::core::render::ResolvedRenderPipeline pipeline;
    const flexraw::core::render::LocalRenderExecutor executor(pipeline);
    const flexraw::core::types::CancellationSource cancellation;
    const std::unique_ptr<flexraw::platform::IProcessMemoryProbe> memoryProbe =
        flexraw::platform::createCurrentProcessMemoryProbe();
    const flexraw::core::measurement::StageTimer endToEndTimer;
    const flexraw::core::render::ResolvedRenderPipelineResult result =
        parser.isSet(desktopOption) ? executeDesktopProductExport(request, cancellation.token())
                                    : executor.execute(request, cancellation.token());
    const std::uint64_t endToEndNanoseconds = endToEndTimer.elapsedNanoseconds();
    const std::optional<flexraw::platform::ProcessMemorySnapshot> memory = memoryProbe->snapshot();

    flexraw::core::measurement::RenderMeasurementRecord record;
    record.runId = toUtf8(parser.value(runIdOption));
    record.mode = parser.isSet(desktopOption) ? "desktop-product-write-raw-image" : "local-resolved-render-smoke";
    record.target = toUtf8(parser.value(targetOption));
    record.sourceLabel = toUtf8(QFileInfo(inputPath).fileName());
    record.sampleIndex = 1;
    record.succeeded = result.hasValue();
    record.render = result.hasValue() ? result.value().stats : result.error().stats;
    record.endToEndNanoseconds = endToEndNanoseconds;
    if (memory.has_value())
    {
        record.peakRssBytes = memory->peakResidentBytes;
    }

    if (result.hasValue())
    {
        QImageReader outputReader(result.value().artifact.outputPath);
        const QSize outputSize = outputReader.size();
        record.width = static_cast<std::uint32_t>(std::max(outputSize.width(), 0));
        record.height = static_cast<std::uint32_t>(std::max(outputSize.height(), 0));
        if (!parser.value(receiptOption).isEmpty())
        {
            QString hashError;
            const QImage decoded = outputReader.read();
            if (decoded.isNull())
            {
                hashError = QCoreApplication::translate("ResolvedRenderSmoke", "Unable to decode lossless artifact: %1")
                                .arg(outputReader.errorString());
            }
            const std::optional<QByteArray> artifactHash = sha256File(result.value().artifact.outputPath, hashError);
            const std::optional<QByteArray> rgbHash =
                decoded.isNull() ? std::nullopt : sha256RgbPixels(decoded, hashError);
            if (!artifactHash.has_value() || !rgbHash.has_value() ||
                !writeReceipt(parser.value(receiptOption),
                              parser.value(runIdOption),
                              parser.value(targetOption),
                              QFileInfo(inputPath).fileName(),
                              profileId,
                              cropValue,
                              rotationValue,
                              parser.isSet(desktopP3Option) ? QStringLiteral("png-display-p3-1920-compression9-v1")
                                                            : QStringLiteral("png-srgb-lossless-v1"),
                              decoded,
                              artifactHash.value_or(QByteArray{}),
                              rgbHash.value_or(QByteArray{})))
            {
                std::cerr << toUtf8(hashError) << '\n';
                return 4;
            }
        }
    }

    flexraw::core::measurement::writeRenderMeasurementCsvHeader(std::cout);
    flexraw::core::measurement::writeRenderMeasurementCsvRow(std::cout, record);
    if (result.hasError())
    {
        std::cerr << toUtf8(result.error().cause.message) << '\n';
        return 3;
    }
    return 0;
}

}  // namespace

// 목적: resolved render smoke용 Qt Core runtime 생성과 local executor 실행
// 입력: argc/argv: benchmark command-line arguments
// 출력: smoke render 성공 또는 실패 process exit code
int main(int argc, char* argv[])
{
    QCoreApplication application(argc, argv);
    QCoreApplication::setApplicationName(QStringLiteral("Flexraw Resolved Render Smoke"));
    return runSmoke(application);
}
