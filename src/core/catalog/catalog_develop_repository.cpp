#include "catalog_develop_repository.h"

#include <array>
#include <cmath>
#include <limits>
#include <utility>

#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSqlError>
#include <QSqlQuery>

#include "catalog_local_mask_codec.h"
#include "catalog_preset_repository.h"
#include "local_mask_document.h"
#include "source_binding.h"

namespace flexraw::core::catalog
{
namespace
{

// 목적: develop persistence 실패를 설명하는 CoreError 값 생성
// 입력: message: 호출자에게 전달할 database 또는 data 오류 설명
// 출력: DatabaseError로 분류된 CoreError 객체
[[nodiscard]] types::CoreError makeDatabaseError(QString message)
{
    return {types::ErrorCode::DatabaseError, std::move(message)};
}

// 목적: optimistic develop save 충돌을 일관된 CoreError로 생성
// 입력: message: caller baseline이 stale임을 설명하는 technical message
// 출력: Conflict로 분류된 CoreError 객체
[[nodiscard]] types::CoreError makeConflictError(QString message)
{
    return {types::ErrorCode::Conflict, std::move(message)};
}

// 목적: HSL recipe의 모든 저장값이 finite normalized 범위인지 검사
// 입력: params — 저장하거나 복원할 HSL 값
// 출력: 모든 값이 [-1, 1]이면 true
[[nodiscard]] bool isValidHsl(const types::HslParams& params)
{
    for (const auto& channel : params.channels)
    {
        for (const float value : {channel.hue, channel.saturation, channel.luminance})
        {
            if (!std::isfinite(value) || value < -1.0F || value > 1.0F)
            {
                return false;
            }
        }
    }
    return true;
}

// 목적: 고정 channel 순서의 HSL recipe를 JSON array로 저장
// 입력: params — validated HSL recipe
// 출력: hue/saturation/luminance object 8개
[[nodiscard]] QJsonArray serializeHsl(const types::HslParams& params)
{
    QJsonArray channels;
    for (const auto& channel : params.channels)
    {
        channels.append(QJsonObject{{QStringLiteral("hue"), channel.hue},
                                    {QStringLiteral("saturation"), channel.saturation},
                                    {QStringLiteral("luminance"), channel.luminance}});
    }
    return channels;
}

// 목적: HSL JSON을 전체 검증한 뒤 recipe에 반영
// 입력: value — 선택적 HSL array, params — 성공 시 반영할 값
// 출력: 누락된 legacy 값 또는 유효한 8개 channel이면 true
[[nodiscard]] bool deserializeHsl(const QJsonValue& value, types::HslParams& params)
{
    if (value.isUndefined())
    {
        return true;
    }
    if (!value.isArray() || value.toArray().size() != static_cast<qsizetype>(params.channels.size()))
    {
        return false;
    }
    const QJsonArray channels = value.toArray();
    types::HslParams decoded;
    for (std::size_t index = 0; index < decoded.channels.size(); ++index)
    {
        const QJsonObject channel = channels.at(static_cast<qsizetype>(index)).toObject();
        if (channel.size() != 3 || !channel.value(QStringLiteral("hue")).isDouble() ||
            !channel.value(QStringLiteral("saturation")).isDouble() ||
            !channel.value(QStringLiteral("luminance")).isDouble())
        {
            return false;
        }
        decoded.channels[index] = {static_cast<float>(channel.value(QStringLiteral("hue")).toDouble()),
                                   static_cast<float>(channel.value(QStringLiteral("saturation")).toDouble()),
                                   static_cast<float>(channel.value(QStringLiteral("luminance")).toDouble())};
    }
    if (!isValidHsl(decoded))
    {
        return false;
    }
    params = decoded;
    return true;
}

// 목적: normalized crop을 stable edge 이름의 JSON object로 저장
// 입력: crop: 검증된 canonical crop edge
// 출력: left/top/right/bottom field를 가진 JSON object
[[nodiscard]] QJsonObject serializeCrop(const types::NormalizedCrop& crop)
{
    return {{QStringLiteral("left"), crop.left},
            {QStringLiteral("top"), crop.top},
            {QStringLiteral("right"), crop.right},
            {QStringLiteral("bottom"), crop.bottom}};
}

// 목적: 선택적 crop JSON을 전체 검증한 뒤 Develop parameter에 반영
// 입력: value: 누락 가능한 crop object, crop: 성공 시 반영할 normalized edge
// 출력: legacy 누락 또는 유효한 crop이면 true
[[nodiscard]] bool deserializeCrop(const QJsonValue& value, types::NormalizedCrop& crop)
{
    if (value.isUndefined())
    {
        return true;
    }
    if (!value.isObject())
    {
        return false;
    }
    const QJsonObject object = value.toObject();
    if (object.size() != 4 || !object.value(QStringLiteral("left")).isDouble() ||
        !object.value(QStringLiteral("top")).isDouble() || !object.value(QStringLiteral("right")).isDouble() ||
        !object.value(QStringLiteral("bottom")).isDouble())
    {
        return false;
    }
    const types::NormalizedCrop decoded{
        object.value(QStringLiteral("left")).toDouble(),
        object.value(QStringLiteral("top")).toDouble(),
        object.value(QStringLiteral("right")).toDouble(),
        object.value(QStringLiteral("bottom")).toDouble(),
    };
    if (!types::isValidNormalizedCrop(decoded))
    {
        return false;
    }
    crop = decoded;
    return true;
}

// 목적: right-angle rotation을 stable Catalog JSON text로 변환
// 입력: rotation: 검증된 user rotation 값
// 출력: none/clockwise_90/rotate_180/counterclockwise_90 중 하나
[[nodiscard]] QString serializeRightAngleRotation(const types::RightAngleRotation rotation)
{
    switch (rotation)
    {
    case types::RightAngleRotation::None:
        return QStringLiteral("none");
    case types::RightAngleRotation::Clockwise90:
        return QStringLiteral("clockwise_90");
    case types::RightAngleRotation::Rotate180:
        return QStringLiteral("rotate_180");
    case types::RightAngleRotation::CounterClockwise90:
        return QStringLiteral("counterclockwise_90");
    }
    return {};
}

// 목적: 선택적 Catalog JSON text에서 right-angle rotation 복원
// 입력: value: 누락 가능한 rotation text, rotation: 성공 시 반영할 값
// 출력: legacy 누락 또는 알려진 rotation이면 true
[[nodiscard]] bool deserializeRightAngleRotation(const QJsonValue& value, types::RightAngleRotation& rotation)
{
    if (value.isUndefined())
    {
        return true;
    }
    if (!value.isString())
    {
        return false;
    }
    const QString encoded = value.toString();
    if (encoded == QStringLiteral("none"))
    {
        rotation = types::RightAngleRotation::None;
    }
    else if (encoded == QStringLiteral("clockwise_90"))
    {
        rotation = types::RightAngleRotation::Clockwise90;
    }
    else if (encoded == QStringLiteral("rotate_180"))
    {
        rotation = types::RightAngleRotation::Rotate180;
    }
    else if (encoded == QStringLiteral("counterclockwise_90"))
    {
        rotation = types::RightAngleRotation::CounterClockwise90;
    }
    else
    {
        return false;
    }
    return true;
}

// 목적: 저장 가능한 develop parameter 범위와 유한값 여부 확인
// 입력: params: 검증할 develop parameter 값
// 출력: 모든 parameter가 처리 가능한 범위면 true
[[nodiscard]] bool isValidDevelopParams(const types::DevelopParams& params)
{
    return isValidHsl(params.hsl) && types::isValidRightAngleRotation(params.rightAngleRotation) &&
           types::isValidNormalizedCrop(params.crop) && std::isfinite(params.exposureEv) &&
           std::isfinite(params.contrast) && std::isfinite(params.highlights) && std::isfinite(params.shadows) &&
           std::isfinite(params.whites) && std::isfinite(params.blacks) && std::isfinite(params.saturation) &&
           std::isfinite(params.vibrance) && std::isfinite(params.whiteBalanceTemperatureKelvin) &&
           std::isfinite(params.whiteBalanceTint) && std::isfinite(params.clarity) && std::isfinite(params.dehaze) &&
           std::isfinite(params.sharpeningAmount) && std::isfinite(params.sharpeningRadius) &&
           std::isfinite(params.sharpeningDetail) && std::isfinite(params.sharpeningMasking) &&
           std::isfinite(params.luminanceNoiseReduction) && std::isfinite(params.colorNoiseReduction) &&
           std::isfinite(params.toneCurveShadows) && std::isfinite(params.toneCurveDarks) &&
           std::isfinite(params.toneCurveLights) && std::isfinite(params.toneCurveHighlights) &&
           std::isfinite(params.pointCurveBlack) && std::isfinite(params.pointCurveShadows) &&
           std::isfinite(params.pointCurveMidtones) && std::isfinite(params.pointCurveHighlights) &&
           std::isfinite(params.pointCurveWhite) &&
           (params.whiteBalanceMode == types::WhiteBalanceMode::AsShot ||
            params.whiteBalanceMode == types::WhiteBalanceMode::Custom) &&
           params.contrast >= -1.0F && params.contrast <= 1.0F && params.highlights >= -1.0F &&
           params.highlights <= 1.0F && params.shadows >= -1.0F && params.shadows <= 1.0F && params.whites >= -1.0F &&
           params.whites <= 1.0F && params.blacks >= -1.0F && params.blacks <= 1.0F && params.saturation >= -1.0F &&
           params.saturation <= 1.0F && params.vibrance >= -1.0F && params.vibrance <= 1.0F &&
           params.whiteBalanceTemperatureKelvin >= 2000.0F && params.whiteBalanceTemperatureKelvin <= 50000.0F &&
           params.whiteBalanceTint >= -1.0F && params.whiteBalanceTint <= 1.0F && params.clarity >= -1.0F &&
           params.clarity <= 1.0F && params.sharpeningAmount >= -1.0F && params.sharpeningAmount <= 1.0F &&
           params.dehaze >= -1.0F && params.dehaze <= 1.0F && params.sharpeningRadius >= 1.0F &&
           params.sharpeningRadius <= 3.0F && params.sharpeningDetail >= -1.0F && params.sharpeningDetail <= 1.0F &&
           params.sharpeningMasking >= 0.0F && params.sharpeningMasking <= 1.0F &&
           params.luminanceNoiseReduction >= 0.0F && params.luminanceNoiseReduction <= 1.0F &&
           params.colorNoiseReduction >= 0.0F && params.colorNoiseReduction <= 1.0F &&
           params.toneCurveShadows >= -1.0F && params.toneCurveShadows <= 1.0F && params.toneCurveDarks >= -1.0F &&
           params.toneCurveDarks <= 1.0F && params.toneCurveLights >= -1.0F && params.toneCurveLights <= 1.0F &&
           params.toneCurveHighlights >= -1.0F && params.toneCurveHighlights <= 1.0F &&
           params.pointCurveBlack >= -1.0F && params.pointCurveBlack <= 1.0F && params.pointCurveShadows >= -1.0F &&
           params.pointCurveShadows <= 1.0F && params.pointCurveMidtones >= -1.0F &&
           params.pointCurveMidtones <= 1.0F && params.pointCurveHighlights >= -1.0F &&
           params.pointCurveHighlights <= 1.0F && params.pointCurveWhite >= -1.0F && params.pointCurveWhite <= 1.0F;
}

// 목적: DevelopParams를 catalog JSON column에 저장할 compact text로 직렬화
// 입력: params: 직렬화할 유효한 develop parameter 값
// 출력: 모든 parameter를 포함하는 UTF-8 JSON text
[[nodiscard]] QString serializeDevelopParams(const types::DevelopParams& params)
{
    const QJsonObject object{
        {QStringLiteral("exposureEv"), params.exposureEv},
        {QStringLiteral("contrast"), params.contrast},
        {QStringLiteral("highlights"), params.highlights},
        {QStringLiteral("shadows"), params.shadows},
        {QStringLiteral("whites"), params.whites},
        {QStringLiteral("blacks"), params.blacks},
        {QStringLiteral("saturation"), params.saturation},
        {QStringLiteral("vibrance"), params.vibrance},
        {QStringLiteral("hsl"), serializeHsl(params.hsl)},
        {QStringLiteral("rightAngleRotation"), serializeRightAngleRotation(params.rightAngleRotation)},
        {QStringLiteral("crop"), serializeCrop(params.crop)},
        {QStringLiteral("whiteBalanceMode"),
         params.whiteBalanceMode == types::WhiteBalanceMode::AsShot ? QStringLiteral("asShot")
                                                                    : QStringLiteral("custom")},
        {QStringLiteral("whiteBalanceTemperatureKelvin"), params.whiteBalanceTemperatureKelvin},
        {QStringLiteral("whiteBalanceTint"), params.whiteBalanceTint},
        {QStringLiteral("clarity"), params.clarity},
        {QStringLiteral("dehaze"), params.dehaze},
        {QStringLiteral("sharpeningAmount"), params.sharpeningAmount},
        {QStringLiteral("sharpeningRadius"), params.sharpeningRadius},
        {QStringLiteral("sharpeningDetail"), params.sharpeningDetail},
        {QStringLiteral("sharpeningMasking"), params.sharpeningMasking},
        {QStringLiteral("luminanceNoiseReduction"), params.luminanceNoiseReduction},
        {QStringLiteral("colorNoiseReduction"), params.colorNoiseReduction},
        {QStringLiteral("toneCurveShadows"), params.toneCurveShadows},
        {QStringLiteral("toneCurveDarks"), params.toneCurveDarks},
        {QStringLiteral("toneCurveLights"), params.toneCurveLights},
        {QStringLiteral("toneCurveHighlights"), params.toneCurveHighlights},
        {QStringLiteral("pointCurveBlack"), params.pointCurveBlack},
        {QStringLiteral("pointCurveShadows"), params.pointCurveShadows},
        {QStringLiteral("pointCurveMidtones"), params.pointCurveMidtones},
        {QStringLiteral("pointCurveHighlights"), params.pointCurveHighlights},
        {QStringLiteral("pointCurveWhite"), params.pointCurveWhite},
    };
    return QString::fromUtf8(QJsonDocument(object).toJson(QJsonDocument::Compact));
}

// 목적: catalog JSON text를 검증된 DevelopParams 값으로 역직렬화
// 입력: json: database에서 읽은 parameter JSON text
// 출력: DevelopParams 또는 구조화된 database 오류
[[nodiscard]] types::Result<types::DevelopParams, types::CoreError> deserializeDevelopParams(const QString& json)
{
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(json.toUtf8(), &parseError);

    if (parseError.error != QJsonParseError::NoError || !document.isObject())
    {
        return types::Result<types::DevelopParams, types::CoreError>::failure(
            makeDatabaseError(QStringLiteral("Catalog develop parameter JSON is invalid.")));
    }

    const QJsonObject object = document.object();
    constexpr std::array<const char*, 8> ParameterNames{
        "exposureEv",
        "contrast",
        "highlights",
        "shadows",
        "whites",
        "blacks",
        "saturation",
        "vibrance",
    };

    for (const char* name : ParameterNames)
    {
        if (!object.value(QString::fromLatin1(name)).isDouble())
        {
            return types::Result<types::DevelopParams, types::CoreError>::failure(
                makeDatabaseError(QStringLiteral("Catalog develop parameter JSON is incomplete.")));
        }
    }

    types::DevelopParams params;
    if (!deserializeHsl(object.value(QStringLiteral("hsl")), params.hsl))
    {
        return types::Result<types::DevelopParams, types::CoreError>::failure(
            makeDatabaseError(QStringLiteral("Catalog HSL parameter JSON is invalid.")));
    }
    if (!deserializeRightAngleRotation(object.value(QStringLiteral("rightAngleRotation")), params.rightAngleRotation))
    {
        return types::Result<types::DevelopParams, types::CoreError>::failure(
            makeDatabaseError(QStringLiteral("Catalog right-angle rotation JSON is invalid.")));
    }
    if (!deserializeCrop(object.value(QStringLiteral("crop")), params.crop))
    {
        return types::Result<types::DevelopParams, types::CoreError>::failure(
            makeDatabaseError(QStringLiteral("Catalog crop parameter JSON is invalid.")));
    }
    params.exposureEv = static_cast<float>(object.value(QStringLiteral("exposureEv")).toDouble());
    params.contrast = static_cast<float>(object.value(QStringLiteral("contrast")).toDouble());
    params.highlights = static_cast<float>(object.value(QStringLiteral("highlights")).toDouble());
    params.shadows = static_cast<float>(object.value(QStringLiteral("shadows")).toDouble());
    params.whites = static_cast<float>(object.value(QStringLiteral("whites")).toDouble());
    params.blacks = static_cast<float>(object.value(QStringLiteral("blacks")).toDouble());
    params.saturation = static_cast<float>(object.value(QStringLiteral("saturation")).toDouble());
    params.vibrance = static_cast<float>(object.value(QStringLiteral("vibrance")).toDouble());

    const bool hasWhiteBalanceValues = object.contains(QStringLiteral("whiteBalanceMode")) ||
                                       object.contains(QStringLiteral("whiteBalanceTemperatureKelvin")) ||
                                       object.contains(QStringLiteral("whiteBalanceTint"));
    if (hasWhiteBalanceValues)
    {
        const QString mode = object.value(QStringLiteral("whiteBalanceMode")).toString();
        if ((mode != QStringLiteral("asShot") && mode != QStringLiteral("custom")) ||
            !object.value(QStringLiteral("whiteBalanceTemperatureKelvin")).isDouble() ||
            !object.value(QStringLiteral("whiteBalanceTint")).isDouble())
        {
            return types::Result<types::DevelopParams, types::CoreError>::failure(
                makeDatabaseError(QStringLiteral("Catalog white balance parameter JSON is invalid.")));
        }

        params.whiteBalanceMode =
            mode == QStringLiteral("asShot") ? types::WhiteBalanceMode::AsShot : types::WhiteBalanceMode::Custom;
        params.whiteBalanceTemperatureKelvin =
            static_cast<float>(object.value(QStringLiteral("whiteBalanceTemperatureKelvin")).toDouble());
        params.whiteBalanceTint = static_cast<float>(object.value(QStringLiteral("whiteBalanceTint")).toDouble());
    }

    if (object.contains(QStringLiteral("clarity")))
    {
        if (!object.value(QStringLiteral("clarity")).isDouble())
        {
            return types::Result<types::DevelopParams, types::CoreError>::failure(
                makeDatabaseError(QStringLiteral("Catalog clarity parameter JSON is invalid.")));
        }

        params.clarity = static_cast<float>(object.value(QStringLiteral("clarity")).toDouble());
    }

    if (object.contains(QStringLiteral("dehaze")))
    {
        if (!object.value(QStringLiteral("dehaze")).isDouble())
        {
            return types::Result<types::DevelopParams, types::CoreError>::failure(
                makeDatabaseError(QStringLiteral("Catalog dehaze parameter JSON is invalid.")));
        }
        params.dehaze = static_cast<float>(object.value(QStringLiteral("dehaze")).toDouble());
    }

    if (object.contains(QStringLiteral("sharpeningAmount")))
    {
        if (!object.value(QStringLiteral("sharpeningAmount")).isDouble())
        {
            return types::Result<types::DevelopParams, types::CoreError>::failure(
                makeDatabaseError(QStringLiteral("Catalog sharpening parameter JSON is invalid.")));
        }
        params.sharpeningAmount = static_cast<float>(object.value(QStringLiteral("sharpeningAmount")).toDouble());
    }

    if (object.contains(QStringLiteral("sharpeningRadius")))
    {
        if (!object.value(QStringLiteral("sharpeningRadius")).isDouble())
        {
            return types::Result<types::DevelopParams, types::CoreError>::failure(
                makeDatabaseError(QStringLiteral("Catalog sharpening radius JSON is invalid.")));
        }
        params.sharpeningRadius = static_cast<float>(object.value(QStringLiteral("sharpeningRadius")).toDouble());
    }

    if (object.contains(QStringLiteral("sharpeningDetail")))
    {
        if (!object.value(QStringLiteral("sharpeningDetail")).isDouble())
        {
            return types::Result<types::DevelopParams, types::CoreError>::failure(
                makeDatabaseError(QStringLiteral("Catalog sharpening detail JSON is invalid.")));
        }
        params.sharpeningDetail = static_cast<float>(object.value(QStringLiteral("sharpeningDetail")).toDouble());
    }

    if (object.contains(QStringLiteral("sharpeningMasking")))
    {
        if (!object.value(QStringLiteral("sharpeningMasking")).isDouble())
        {
            return types::Result<types::DevelopParams, types::CoreError>::failure(
                makeDatabaseError(QStringLiteral("Catalog sharpening masking JSON is invalid.")));
        }
        params.sharpeningMasking = static_cast<float>(object.value(QStringLiteral("sharpeningMasking")).toDouble());
    }

    if (object.contains(QStringLiteral("luminanceNoiseReduction")))
    {
        if (!object.value(QStringLiteral("luminanceNoiseReduction")).isDouble())
        {
            return types::Result<types::DevelopParams, types::CoreError>::failure(
                makeDatabaseError(QStringLiteral("Catalog luminance noise reduction JSON is invalid.")));
        }
        params.luminanceNoiseReduction =
            static_cast<float>(object.value(QStringLiteral("luminanceNoiseReduction")).toDouble());
    }

    if (object.contains(QStringLiteral("colorNoiseReduction")))
    {
        if (!object.value(QStringLiteral("colorNoiseReduction")).isDouble())
        {
            return types::Result<types::DevelopParams, types::CoreError>::failure(
                makeDatabaseError(QStringLiteral("Catalog color noise reduction JSON is invalid.")));
        }
        params.colorNoiseReduction = static_cast<float>(object.value(QStringLiteral("colorNoiseReduction")).toDouble());
    }

    constexpr std::array<const char*, 4> ToneCurveNames{
        "toneCurveShadows", "toneCurveDarks", "toneCurveLights", "toneCurveHighlights"};
    for (const char* name : ToneCurveNames)
    {
        if (object.contains(QString::fromLatin1(name)) && !object.value(QString::fromLatin1(name)).isDouble())
        {
            return types::Result<types::DevelopParams, types::CoreError>::failure(
                makeDatabaseError(QStringLiteral("Catalog tone curve parameter JSON is invalid.")));
        }
    }
    params.toneCurveShadows = static_cast<float>(object.value(QStringLiteral("toneCurveShadows")).toDouble());
    params.toneCurveDarks = static_cast<float>(object.value(QStringLiteral("toneCurveDarks")).toDouble());
    params.toneCurveLights = static_cast<float>(object.value(QStringLiteral("toneCurveLights")).toDouble());
    params.toneCurveHighlights = static_cast<float>(object.value(QStringLiteral("toneCurveHighlights")).toDouble());

    constexpr std::array<const char*, 5> PointCurveNames{
        "pointCurveBlack", "pointCurveShadows", "pointCurveMidtones", "pointCurveHighlights", "pointCurveWhite"};
    for (const char* name : PointCurveNames)
    {
        if (object.contains(QString::fromLatin1(name)) && !object.value(QString::fromLatin1(name)).isDouble())
        {
            return types::Result<types::DevelopParams, types::CoreError>::failure(
                makeDatabaseError(QStringLiteral("Catalog point curve parameter JSON is invalid.")));
        }
    }
    params.pointCurveBlack = static_cast<float>(object.value(QStringLiteral("pointCurveBlack")).toDouble());
    params.pointCurveShadows = static_cast<float>(object.value(QStringLiteral("pointCurveShadows")).toDouble());
    params.pointCurveMidtones = static_cast<float>(object.value(QStringLiteral("pointCurveMidtones")).toDouble());
    params.pointCurveHighlights = static_cast<float>(object.value(QStringLiteral("pointCurveHighlights")).toDouble());
    params.pointCurveWhite = static_cast<float>(object.value(QStringLiteral("pointCurveWhite")).toDouble());

    if (!isValidDevelopParams(params))
    {
        return types::Result<types::DevelopParams, types::CoreError>::failure(
            makeDatabaseError(QStringLiteral("Catalog develop parameter values are invalid.")));
    }

    return types::Result<types::DevelopParams, types::CoreError>::success(params);
}

// 목적: source path compatibility API가 processing 가능한 photo만 resolve하도록 binding state 확인
// 입력: database: 조회할 SQLite connection, photoId: source path에서 찾은 identity
// 출력: processing 가능한 PhotoId 또는 invalid state·resolution conflict·database 오류
[[nodiscard]] types::Result<types::PhotoId, types::CoreError> requireProcessableSource(QSqlDatabase& database,
                                                                                       types::PhotoId photoId)
{
    QSqlQuery query(database);
    query.prepare(QStringLiteral("SELECT source_binding_state FROM photos WHERE id = :photoId"));
    query.bindValue(QStringLiteral(":photoId"), photoId.value);
    if (!query.exec() || !query.next())
    {
        return types::Result<types::PhotoId, types::CoreError>::failure(
            makeDatabaseError(QStringLiteral("Unable to read catalog source state: %1").arg(query.lastError().text())));
    }

    const int stateValue = query.value(0).toInt();
    if (!isSourceBindingState(stateValue))
    {
        return types::Result<types::PhotoId, types::CoreError>::failure(
            makeDatabaseError(QStringLiteral("Catalog source state is invalid.")));
    }
    if (!allowsSourceProcessing(static_cast<SourceBindingState>(stateValue)))
    {
        return types::Result<types::PhotoId, types::CoreError>::failure(
            {types::ErrorCode::Conflict, QStringLiteral("Catalog source requires resolution before processing.")});
    }

    return types::Result<types::PhotoId, types::CoreError>::success(photoId);
}

// 목적: photos.source_path에 binding된 processing 가능 catalog-local PhotoId 조회
// 입력: database: 조회할 열린 SQLite connection, sourcePath: 현재 source locator
// 출력: PhotoId 또는 NotFound·Conflict·DatabaseError
[[nodiscard]] types::Result<types::PhotoId, types::CoreError> findPhotoId(QSqlDatabase& database,
                                                                          const QString& sourcePath)
{
    QSqlQuery query(database);
    query.prepare(QStringLiteral("SELECT id FROM photos WHERE source_path = :sourcePath"));
    query.bindValue(QStringLiteral(":sourcePath"), sourcePath);

    if (!query.exec())
    {
        return types::Result<types::PhotoId, types::CoreError>::failure(
            makeDatabaseError(QStringLiteral("Unable to find catalog photo: %1").arg(query.lastError().text())));
    }

    if (!query.next())
    {
        return types::Result<types::PhotoId, types::CoreError>::failure(
            {types::ErrorCode::NotFound, QStringLiteral("Catalog photo does not exist.")});
    }

    return requireProcessableSource(database, {query.value(0).toLongLong()});
}

// 목적: PhotoId가 develop state를 저장할 수 있는 catalog photo인지 확인
// 입력: database: 조회할 SQLite connection, photoId: 확인할 catalog-local identity
// 출력: 존재하는 photo면 성공 표식, 그 외 InvalidArgument·NotFound·DatabaseError
[[nodiscard]] types::Result<std::monostate, types::CoreError> requirePhoto(QSqlDatabase& database,
                                                                           types::PhotoId photoId)
{
    if (!types::isValidPhotoId(photoId))
    {
        return types::Result<std::monostate, types::CoreError>::failure(
            {types::ErrorCode::InvalidArgument, QStringLiteral("Photo ID must be positive.")});
    }

    QSqlQuery query(database);
    query.prepare(QStringLiteral("SELECT 1 FROM photos WHERE id = :photoId"));
    query.bindValue(QStringLiteral(":photoId"), photoId.value);
    if (!query.exec())
    {
        return types::Result<std::monostate, types::CoreError>::failure(
            makeDatabaseError(QStringLiteral("Unable to validate catalog photo: %1").arg(query.lastError().text())));
    }
    if (!query.next())
    {
        return types::Result<std::monostate, types::CoreError>::failure(
            {types::ErrorCode::NotFound, QStringLiteral("Catalog photo does not exist.")});
    }

    return types::Result<std::monostate, types::CoreError>::success({});
}

}  // namespace

// 목적: 열린 catalog database에 연결된 develop state repository 생성
// 입력: database: develop state table을 보유한 열린 CatalogDatabase
// 출력: 초기화된 CatalogDevelopRepository 객체
CatalogDevelopRepository::CatalogDevelopRepository(CatalogDatabase& database) : m_database(database) {}

// 목적: global/local recipe와 persisted revision을 동일 row에서 복원
// 입력: photoId: catalog-local identity
// 출력: 전체 state 또는 malformed/unsupported/database 오류
CatalogDevelopRecipeStateResult CatalogDevelopRepository::loadRecipeState(types::PhotoId photoId) const
{
    const auto photo = requirePhoto(m_database.m_database, photoId);
    if (photo.hasError())
    {
        return CatalogDevelopRecipeStateResult::failure(photo.error());
    }
    QSqlQuery query(m_database.m_database);
    query.prepare(
        QStringLiteral("SELECT params_json, local_masks_json, revision FROM develop_params WHERE photo_id = :photoId"));
    query.bindValue(QStringLiteral(":photoId"), photoId.value);
    if (!query.exec())
    {
        return CatalogDevelopRecipeStateResult::failure(makeDatabaseError(
            QStringLiteral("Unable to load catalog develop state: %1").arg(query.lastError().text())));
    }
    if (!query.next())
    {
        return CatalogDevelopRecipeStateResult::success(std::nullopt);
    }
    const auto params = deserializeDevelopParams(query.value(0).toString());
    const auto local = decodeLocalMaskDocument(query.value(1).toString());
    bool validRevision = false;
    const qint64 revision = query.value(2).toLongLong(&validRevision);
    if (params.hasError())
    {
        return CatalogDevelopRecipeStateResult::failure(params.error());
    }
    if (local.hasError())
    {
        return CatalogDevelopRecipeStateResult::failure(local.error());
    }
    if (!validRevision || revision <= 0)
    {
        return CatalogDevelopRecipeStateResult::failure(
            makeDatabaseError(QStringLiteral("Catalog develop revision is invalid.")));
    }
    return CatalogDevelopRecipeStateResult::success(
        CatalogDevelopRecipeState{{params.value(), local.value()}, static_cast<types::DevelopRevision>(revision)});
}

// 목적: global/local JSON과 revision을 한 optimistic CAS 문장으로 저장
// 입력: photoId/recipe: 저장 값, expectedRevision: 전체 recipe baseline
// 출력: 함께 저장된 state 또는 기존 typed validation/conflict/database 오류
CatalogDevelopRecipeSaveResult CatalogDevelopRepository::saveRecipeState(types::PhotoId photoId,
                                                                         const types::DevelopRecipe& recipe,
                                                                         types::DevelopRevision expectedRevision)
{
    if (!isValidDevelopParams(recipe.params) ||
        develop::findLocalMaskDocumentValidationIssue(recipe.localMasks).has_value() ||
        expectedRevision >= static_cast<types::DevelopRevision>(std::numeric_limits<qint64>::max()))
    {
        return CatalogDevelopRecipeSaveResult::failure(
            {types::ErrorCode::InvalidArgument, QStringLiteral("Develop recipe or expected revision is invalid.")});
    }
    const auto photo = requirePhoto(m_database.m_database, photoId);
    if (photo.hasError())
    {
        return CatalogDevelopRecipeSaveResult::failure(photo.error());
    }
    const auto localJson = encodeLocalMaskDocument(recipe.localMasks);
    if (localJson.hasError())
    {
        return CatalogDevelopRecipeSaveResult::failure(localJson.error());
    }
    QSqlQuery query(m_database.m_database);
    if (expectedRevision == 0)
    {
        query.prepare(QStringLiteral(
            "INSERT INTO develop_params (photo_id, params_json, local_masks_json, updated_at_ms, revision) "
            "VALUES (:photoId, :params, :local, :updatedAtMs, 1) ON CONFLICT(photo_id) DO NOTHING"));
    }
    else
    {
        query.prepare(QStringLiteral("UPDATE develop_params SET params_json = :params, local_masks_json = :local, "
                                     "updated_at_ms = :updatedAtMs, revision = revision + 1 WHERE photo_id = :photoId "
                                     "AND revision = :expectedRevision"));
        query.bindValue(QStringLiteral(":expectedRevision"), static_cast<qint64>(expectedRevision));
    }
    query.bindValue(QStringLiteral(":photoId"), photoId.value);
    query.bindValue(QStringLiteral(":params"), serializeDevelopParams(recipe.params));
    query.bindValue(QStringLiteral(":local"), localJson.value());
    query.bindValue(QStringLiteral(":updatedAtMs"), QDateTime::currentMSecsSinceEpoch());
    if (!query.exec())
    {
        return CatalogDevelopRecipeSaveResult::failure(makeDatabaseError(
            QStringLiteral("Unable to save catalog develop state: %1").arg(query.lastError().text())));
    }
    if (query.numRowsAffected() != 1)
    {
        return CatalogDevelopRecipeSaveResult::failure(
            makeConflictError(QStringLiteral("Catalog develop state changed after the caller loaded it.")));
    }
    return CatalogDevelopRecipeSaveResult::success({recipe, expectedRevision + 1});
}

// 목적: 명시적 global patch에서 현재 local document를 보존하며 CAS 실행
// 입력: photoId/params와 caller의 전체 persisted revision
// 출력: local 내용이 누락되지 않은 저장 결과
CatalogDevelopRecipeSaveResult CatalogDevelopRepository::patchGlobalParams(types::PhotoId photoId,
                                                                           const types::DevelopParams& params,
                                                                           types::DevelopRevision expectedRevision)
{
    if (!isValidDevelopParams(params))
    {
        return CatalogDevelopRecipeSaveResult::failure(
            {types::ErrorCode::InvalidArgument, QStringLiteral("Develop parameters are invalid.")});
    }
    const auto current = loadRecipeState(photoId);
    if (current.hasError())
    {
        return CatalogDevelopRecipeSaveResult::failure(current.error());
    }
    auto recipe = current.value().has_value() ? current.value()->recipe : types::DevelopRecipe{};
    recipe.params = params;
    return saveRecipeState(photoId, recipe, expectedRevision);
}

// 목적: 안정적 photo identity의 저장된 현재 develop parameter를 조회
// 입력: photoId: 조회할 catalog-local PhotoId
// 출력: 저장값 또는 아직 저장되지 않았으면 빈 값
CatalogDevelopParamsResult CatalogDevelopRepository::loadParams(types::PhotoId photoId) const
{
    const auto state = loadState(photoId);
    if (state.hasError())
    {
        return CatalogDevelopParamsResult::failure(state.error());
    }
    return CatalogDevelopParamsResult::success(state.value().has_value() ? std::optional{state.value()->params}
                                                                         : std::nullopt);
}

// 목적: 안정적 photo identity의 저장된 develop parameter와 persisted revision 조회
// 입력: photoId: 조회할 catalog-local PhotoId
// 출력: 저장된 state 또는 아직 저장되지 않았으면 빈 값
CatalogDevelopStateResult CatalogDevelopRepository::loadState(types::PhotoId photoId) const
{
    const auto state = loadRecipeState(photoId);
    if (state.hasError())
    {
        return CatalogDevelopStateResult::failure(state.error());
    }
    if (!state.value().has_value())
    {
        return CatalogDevelopStateResult::success(std::nullopt);
    }
    if (!state.value()->recipe.localMasks.masks.empty())
    {
        return CatalogDevelopStateResult::failure(
            {types::ErrorCode::UnsupportedFormat, QStringLiteral("A global-only reader cannot consume local masks.")});
    }
    return CatalogDevelopStateResult::success(
        CatalogDevelopState{state.value()->recipe.params, state.value()->revision});
}

// 목적: caller가 읽은 revision과 일치할 때만 develop state를 원자적으로 저장
// 입력: photoId: 저장할 PhotoId, params: 새 parameter, expectedRevision: caller의 persisted baseline revision
// 출력: 증가한 revision을 포함한 state 또는 revision conflict·database 오류
CatalogDevelopSaveResult CatalogDevelopRepository::saveState(types::PhotoId photoId,
                                                             const types::DevelopParams& params,
                                                             types::DevelopRevision expectedRevision)
{
    if (!isValidDevelopParams(params) ||
        expectedRevision >= static_cast<types::DevelopRevision>(std::numeric_limits<qint64>::max()))
    {
        return CatalogDevelopSaveResult::failure(
            {types::ErrorCode::InvalidArgument, QStringLiteral("Develop state or expected revision is invalid.")});
    }
    const auto current = loadRecipeState(photoId);
    if (current.hasError())
    {
        return CatalogDevelopSaveResult::failure(current.error());
    }
    if (current.value().has_value() && !current.value()->recipe.localMasks.masks.empty())
    {
        return CatalogDevelopSaveResult::failure(
            {types::ErrorCode::UnsupportedFormat, QStringLiteral("A global-only writer cannot replace local masks.")});
    }
    const auto saved = saveRecipeState(photoId, {params, {}}, expectedRevision);
    return saved.hasError() ? CatalogDevelopSaveResult::failure(saved.error())
                            : CatalogDevelopSaveResult::success({saved.value().recipe.params, saved.value().revision});
}

// 목적: 안정적 photo identity의 현재 develop parameter를 추가 또는 갱신
// 입력: photoId: 저장할 catalog-local PhotoId, params: 저장할 develop parameter 값
// 출력: 성공 표식 또는 구조화된 오류
CatalogDevelopStoreResult CatalogDevelopRepository::saveParams(types::PhotoId photoId,
                                                               const types::DevelopParams& params)
{
    if (!isValidDevelopParams(params))
    {
        return CatalogDevelopStoreResult::failure(
            {types::ErrorCode::InvalidArgument, QStringLiteral("Develop parameters are invalid.")});
    }
    QSqlQuery begin(m_database.m_database);
    if (!begin.exec(QStringLiteral("BEGIN IMMEDIATE")))
    {
        return CatalogDevelopStoreResult::failure(makeDatabaseError(
            QStringLiteral("Unable to begin guarded Develop write: %1").arg(begin.lastError().text())));
    }
    const auto fail = [&](const types::CoreError& error) {
        (void)m_database.m_database.rollback();
        return CatalogDevelopStoreResult::failure(error);
    };
    const auto current = loadRecipeState(photoId);
    if (current.hasError())
    {
        return fail(current.error());
    }
    if (current.value().has_value() && !current.value()->recipe.localMasks.masks.empty())
    {
        return fail(
            {types::ErrorCode::UnsupportedFormat, QStringLiteral("A global-only writer cannot replace local masks.")});
    }
    const auto revision = current.value().has_value() ? current.value()->revision : 0;
    const auto saved = saveRecipeState(photoId, {params, {}}, revision);
    if (saved.hasError())
    {
        return fail(saved.error());
    }
    if (!m_database.m_database.commit())
    {
        return fail(makeDatabaseError(QStringLiteral("Unable to commit guarded Develop write: %1")
                                          .arg(m_database.m_database.lastError().text())));
    }
    return CatalogDevelopStoreResult::success({});
}

// 목적: 안정적 photo identity의 develop history 끝에 현재 parameter snapshot을 추가
// 입력: photoId: snapshot을 추가할 PhotoId, params: 저장할 develop parameter 값
// 출력: 사진별 단조 증가 step ID 또는 구조화된 오류
CatalogDevelopHistoryStoreResult CatalogDevelopRepository::appendHistory(types::PhotoId photoId,
                                                                         const types::DevelopParams& params)
{
    if (!isValidDevelopParams(params))
    {
        return CatalogDevelopHistoryStoreResult::failure(
            {types::ErrorCode::InvalidArgument, QStringLiteral("Develop parameters are invalid.")});
    }

    QSqlDatabase& database = m_database.m_database;

    if (!database.transaction())
    {
        return CatalogDevelopHistoryStoreResult::failure(
            makeDatabaseError(QStringLiteral("Unable to begin catalog develop history transaction: %1")
                                  .arg(database.lastError().text())));
    }

    const types::Result<std::monostate, types::CoreError> photo = requirePhoto(database, photoId);

    if (photo.hasError())
    {
        database.rollback();
        return CatalogDevelopHistoryStoreResult::failure(photo.error());
    }

    QSqlQuery nextStepQuery(database);
    nextStepQuery.prepare(
        QStringLiteral("SELECT COALESCE(MAX(step_id), 0) + 1 FROM develop_history WHERE photo_id = :photoId"));
    nextStepQuery.bindValue(QStringLiteral(":photoId"), photoId.value);

    if (!nextStepQuery.exec() || !nextStepQuery.next())
    {
        database.rollback();
        return CatalogDevelopHistoryStoreResult::failure(
            makeDatabaseError(QStringLiteral("Unable to determine catalog develop history step: %1")
                                  .arg(nextStepQuery.lastError().text())));
    }

    const qint64 stepId = nextStepQuery.value(0).toLongLong();
    QSqlQuery insertQuery(database);
    insertQuery.prepare(QStringLiteral("INSERT INTO develop_history (photo_id, step_id, params_json, created_at_ms) "
                                       "VALUES (:photoId, :stepId, :params, :createdAtMs)"));
    insertQuery.bindValue(QStringLiteral(":photoId"), photoId.value);
    insertQuery.bindValue(QStringLiteral(":stepId"), stepId);
    insertQuery.bindValue(QStringLiteral(":params"), serializeDevelopParams(params));
    insertQuery.bindValue(QStringLiteral(":createdAtMs"), QDateTime::currentMSecsSinceEpoch());

    if (!insertQuery.exec() || !database.commit())
    {
        database.rollback();
        return CatalogDevelopHistoryStoreResult::failure(makeDatabaseError(
            QStringLiteral("Unable to save catalog develop history: %1").arg(insertQuery.lastError().text())));
    }

    return CatalogDevelopHistoryStoreResult::success(stepId);
}

// 목적: 안정적 photo identity의 develop history snapshot을 생성 순서대로 조회
// 입력: photoId: 조회할 catalog-local PhotoId
// 출력: 오래된 순서의 history entry 목록 또는 구조화된 오류
CatalogDevelopHistoryResult CatalogDevelopRepository::listHistory(types::PhotoId photoId) const
{
    const types::Result<std::monostate, types::CoreError> photo = requirePhoto(m_database.m_database, photoId);

    if (photo.hasError())
    {
        return CatalogDevelopHistoryResult::failure(photo.error());
    }

    QSqlQuery query(m_database.m_database);
    query.prepare(QStringLiteral("SELECT step_id, params_json, created_at_ms FROM develop_history "
                                 "WHERE photo_id = :photoId ORDER BY step_id"));
    query.bindValue(QStringLiteral(":photoId"), photoId.value);

    if (!query.exec())
    {
        return CatalogDevelopHistoryResult::failure(makeDatabaseError(
            QStringLiteral("Unable to list catalog develop history: %1").arg(query.lastError().text())));
    }

    QVector<DevelopHistoryEntry> entries;

    while (query.next())
    {
        const types::Result<types::DevelopParams, types::CoreError> params =
            deserializeDevelopParams(query.value(1).toString());

        if (params.hasError())
        {
            return CatalogDevelopHistoryResult::failure(params.error());
        }

        entries.push_back({query.value(0).toLongLong(), params.value(), query.value(2).toLongLong()});
    }

    return CatalogDevelopHistoryResult::success(std::move(entries));
}

// 목적: CatalogOrchestrator migration 전 source path를 PhotoId로 resolve해 develop parameter 조회
// 입력: sourcePath: photos.source_path에 binding된 현재 locator
// 출력: 저장값 또는 아직 저장되지 않았으면 빈 값
CatalogDevelopParamsResult CatalogDevelopRepository::loadParams(const QString& sourcePath) const
{
    const types::Result<types::PhotoId, types::CoreError> photoId = findPhotoId(m_database.m_database, sourcePath);
    return photoId.hasError() ? CatalogDevelopParamsResult::failure(photoId.error()) : loadParams(photoId.value());
}

// 목적: CatalogOrchestrator migration 전 source path를 PhotoId로 resolve해 develop parameter 저장
// 입력: sourcePath: photos.source_path locator, params: 저장할 develop parameter 값
// 출력: 성공 표식 또는 구조화된 오류
CatalogDevelopStoreResult CatalogDevelopRepository::saveParams(const QString& sourcePath,
                                                               const types::DevelopParams& params)
{
    const types::Result<types::PhotoId, types::CoreError> photoId = findPhotoId(m_database.m_database, sourcePath);
    return photoId.hasError() ? CatalogDevelopStoreResult::failure(photoId.error())
                              : saveParams(photoId.value(), params);
}

// 목적: CatalogOrchestrator migration 전 source path를 PhotoId로 resolve해 history snapshot 추가
// 입력: sourcePath: photos.source_path locator, params: 저장할 develop parameter 값
// 출력: 사진별 단조 증가 step ID 또는 구조화된 오류
CatalogDevelopHistoryStoreResult CatalogDevelopRepository::appendHistory(const QString& sourcePath,
                                                                         const types::DevelopParams& params)
{
    const types::Result<types::PhotoId, types::CoreError> photoId = findPhotoId(m_database.m_database, sourcePath);
    return photoId.hasError() ? CatalogDevelopHistoryStoreResult::failure(photoId.error())
                              : appendHistory(photoId.value(), params);
}

// 목적: CatalogOrchestrator migration 전 source path를 PhotoId로 resolve해 history 조회
// 입력: sourcePath: photos.source_path에 binding된 현재 locator
// 출력: 오래된 순서의 history entry 목록 또는 구조화된 오류
CatalogDevelopHistoryResult CatalogDevelopRepository::listHistory(const QString& sourcePath) const
{
    const types::Result<types::PhotoId, types::CoreError> photoId = findPhotoId(m_database.m_database, sourcePath);
    return photoId.hasError() ? CatalogDevelopHistoryResult::failure(photoId.error()) : listHistory(photoId.value());
}

// 목적: 저장 요청의 preset 이름과 category를 정규화하고 parameter를 검증
// 입력: definition: 저장할 사용자 preset 정의
// 출력: 정규화된 preset 정의 또는 입력 검증 오류
[[nodiscard]] types::Result<preset::PresetDefinition, types::CoreError> normalizePresetDefinition(
    const preset::PresetDefinition& definition)
{
    preset::PresetDefinition normalized{definition.name.trimmed(), definition.category.trimmed(), definition.params};

    if (normalized.name.isEmpty())
    {
        return types::Result<preset::PresetDefinition, types::CoreError>::failure(
            {types::ErrorCode::InvalidArgument, QStringLiteral("Preset name is empty.")});
    }

    if (!isValidDevelopParams(normalized.params))
    {
        return types::Result<preset::PresetDefinition, types::CoreError>::failure(
            {types::ErrorCode::InvalidArgument, QStringLiteral("Preset develop parameters are invalid.")});
    }

    return types::Result<preset::PresetDefinition, types::CoreError>::success(std::move(normalized));
}

// 목적: 현재 SQL query 행을 CatalogPreset 값으로 변환
// 입력: query: id, name, category, params_json, created_at_ms, updated_at_ms를 가진 현재 행
// 출력: 변환된 preset 또는 parameter JSON 오류
[[nodiscard]] CatalogPresetLoadResult readCatalogPreset(const QSqlQuery& query)
{
    const types::Result<types::DevelopParams, types::CoreError> params =
        deserializeDevelopParams(query.value(3).toString());

    if (params.hasError())
    {
        return CatalogPresetLoadResult::failure(params.error());
    }

    return CatalogPresetLoadResult::success(CatalogPreset{
        query.value(0).toLongLong(),
        preset::PresetDefinition{query.value(1).toString(), query.value(2).toString(), params.value()},
        query.value(4).toLongLong(),
        query.value(5).toLongLong(),
    });
}

// 목적: 열린 catalog database에 연결된 preset repository 생성
// 입력: database: presets table을 보유한 열린 CatalogDatabase
// 출력: 초기화된 CatalogPresetRepository 객체
CatalogPresetRepository::CatalogPresetRepository(CatalogDatabase& database) : m_database(database) {}

// 목적: 이름과 category 기준으로 preset을 추가 또는 갱신
// 입력: definition: 저장할 preset 이름, category, develop parameter
// 출력: 추가 또는 갱신된 preset ID 또는 구조화된 오류
CatalogPresetStoreResult CatalogPresetRepository::save(const preset::PresetDefinition& definition)
{
    const types::Result<preset::PresetDefinition, types::CoreError> normalized = normalizePresetDefinition(definition);

    if (normalized.hasError())
    {
        return CatalogPresetStoreResult::failure(normalized.error());
    }

    const qint64 timestamp = QDateTime::currentMSecsSinceEpoch();
    QSqlQuery saveQuery(m_database.m_database);
    saveQuery.prepare(QStringLiteral("INSERT INTO presets (name, category, params_json, created_at_ms, updated_at_ms) "
                                     "VALUES (:name, :category, :params, :createdAtMs, :updatedAtMs) "
                                     "ON CONFLICT(category, name) DO UPDATE SET "
                                     "params_json = excluded.params_json, updated_at_ms = excluded.updated_at_ms"));
    saveQuery.bindValue(QStringLiteral(":name"), normalized.value().name);
    saveQuery.bindValue(QStringLiteral(":category"), normalized.value().category);
    saveQuery.bindValue(QStringLiteral(":params"), serializeDevelopParams(normalized.value().params));
    saveQuery.bindValue(QStringLiteral(":createdAtMs"), timestamp);
    saveQuery.bindValue(QStringLiteral(":updatedAtMs"), timestamp);

    if (!saveQuery.exec())
    {
        return CatalogPresetStoreResult::failure(
            makeDatabaseError(QStringLiteral("Unable to save catalog preset: %1").arg(saveQuery.lastError().text())));
    }

    QSqlQuery idQuery(m_database.m_database);
    idQuery.prepare(QStringLiteral("SELECT id FROM presets WHERE category = :category AND name = :name"));
    idQuery.bindValue(QStringLiteral(":category"), normalized.value().category);
    idQuery.bindValue(QStringLiteral(":name"), normalized.value().name);

    if (!idQuery.exec() || !idQuery.next())
    {
        return CatalogPresetStoreResult::failure(makeDatabaseError(
            QStringLiteral("Unable to read saved catalog preset: %1").arg(idQuery.lastError().text())));
    }

    return CatalogPresetStoreResult::success(idQuery.value(0).toLongLong());
}

// 목적: preset ID로 저장된 preset을 조회
// 입력: presetId: 조회할 presets.id 값
// 출력: 저장된 preset 또는 NotFound/DatabaseError
CatalogPresetLoadResult CatalogPresetRepository::load(const qint64 presetId) const
{
    if (presetId <= 0)
    {
        return CatalogPresetLoadResult::failure(
            {types::ErrorCode::InvalidArgument, QStringLiteral("Preset ID must be positive.")});
    }

    QSqlQuery query(m_database.m_database);
    query.prepare(QStringLiteral("SELECT id, name, category, params_json, created_at_ms, updated_at_ms "
                                 "FROM presets WHERE id = :id"));
    query.bindValue(QStringLiteral(":id"), presetId);

    if (!query.exec())
    {
        return CatalogPresetLoadResult::failure(
            makeDatabaseError(QStringLiteral("Unable to load catalog preset: %1").arg(query.lastError().text())));
    }

    if (!query.next())
    {
        return CatalogPresetLoadResult::failure({types::ErrorCode::NotFound, QStringLiteral("Preset does not exist.")});
    }

    return readCatalogPreset(query);
}

// 목적: 저장된 preset을 category와 name 순서로 조회
// 입력: 없음
// 출력: 정렬된 preset 목록 또는 구조화된 database 오류
CatalogPresetListResult CatalogPresetRepository::list() const
{
    QSqlQuery query(m_database.m_database);

    if (!query.exec(QStringLiteral("SELECT id, name, category, params_json, created_at_ms, updated_at_ms FROM presets "
                                   "ORDER BY category COLLATE NOCASE, name COLLATE NOCASE, id")))
    {
        return CatalogPresetListResult::failure(
            makeDatabaseError(QStringLiteral("Unable to list catalog presets: %1").arg(query.lastError().text())));
    }

    QVector<CatalogPreset> presets;

    while (query.next())
    {
        const CatalogPresetLoadResult preset = readCatalogPreset(query);

        if (preset.hasError())
        {
            return CatalogPresetListResult::failure(preset.error());
        }

        presets.push_back(preset.value());
    }

    return CatalogPresetListResult::success(std::move(presets));
}

// 목적: preset ID에 해당하는 사용자 preset 삭제
// 입력: presetId: 삭제할 presets.id 값
// 출력: 성공 표식 또는 NotFound/DatabaseError
CatalogPresetRemoveResult CatalogPresetRepository::remove(const qint64 presetId)
{
    if (presetId <= 0)
    {
        return CatalogPresetRemoveResult::failure(
            {types::ErrorCode::InvalidArgument, QStringLiteral("Preset ID must be positive.")});
    }

    QSqlQuery query(m_database.m_database);
    query.prepare(QStringLiteral("DELETE FROM presets WHERE id = :id"));
    query.bindValue(QStringLiteral(":id"), presetId);

    if (!query.exec())
    {
        return CatalogPresetRemoveResult::failure(
            makeDatabaseError(QStringLiteral("Unable to remove catalog preset: %1").arg(query.lastError().text())));
    }

    if (query.numRowsAffected() == 0)
    {
        return CatalogPresetRemoveResult::failure(
            {types::ErrorCode::NotFound, QStringLiteral("Preset does not exist.")});
    }

    return CatalogPresetRemoveResult::success({});
}

}  // namespace flexraw::core::catalog
