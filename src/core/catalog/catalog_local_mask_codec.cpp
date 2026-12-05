#include "catalog_local_mask_codec.h"

#include <algorithm>
#include <cmath>
#include <limits>

#include <QByteArray>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStringList>

#include "local_mask_document.h"

namespace flexraw::core::catalog
{
namespace
{

// 목적: versioned object에 필수 field 외의 무시될 값이 없는지 확인
// 입력: object: 검사할 JSON object, keys: 해당 version의 정확한 field 집합
// 출력: 모든 field가 정확히 한 집합을 이루면 true
[[nodiscard]] bool hasExactKeys(const QJsonObject& object, const QStringList& keys)
{
    return object.size() == keys.size() &&
           std::all_of(keys.begin(), keys.end(), [&](const QString& key) { return object.contains(key); });
}

// 목적: normalized point를 JSON object로 변환
// 입력: point: finite anchor
// 출력: x/y를 보존하는 JSON value
[[nodiscard]] QJsonObject encodePoint(const types::LocalMaskPoint point)
{
    return {{QStringLiteral("x"), point.x}, {QStringLiteral("y"), point.y}};
}

// 목적: JSON double을 finite 값으로 복원
// 입력: value: 검사할 JSON value, output: 성공 시 기록할 값
// 출력: finite number이면 true
[[nodiscard]] bool readNumber(const QJsonValue& value, double& output)
{
    if (!value.isDouble() || !std::isfinite(value.toDouble()))
    {
        return false;
    }
    output = value.toDouble();
    return true;
}

// 목적: JSON normalized point의 두 finite 좌표 복원
// 입력: value: x/y object, output: 성공 시 기록할 point
// 출력: 정확한 point object이면 true; 화면 밖 좌표는 그대로 허용
[[nodiscard]] bool readPoint(const QJsonValue& value, types::LocalMaskPoint& output)
{
    const auto object = value.toObject();
    return value.isObject() && hasExactKeys(object, {QStringLiteral("x"), QStringLiteral("y")}) &&
           readNumber(object.value(QStringLiteral("x")), output.x) &&
           readNumber(object.value(QStringLiteral("y")), output.y);
}

// 목적: uint32 geometry field를 truncation 없이 복원
// 입력: value: JSON number, output: 성공 시 기록할 geometry 값
// 출력: uint32 범위 정수이면 true
[[nodiscard]] bool readExtent(const QJsonValue& value, std::uint32_t& output)
{
    double number = 0.0;
    if (!readNumber(value, number) || number < 0.0 || number > std::numeric_limits<std::uint32_t>::max() ||
        std::floor(number) != number)
    {
        return false;
    }
    output = static_cast<std::uint32_t>(number);
    return true;
}

// 목적: 64-bit source metadata를 JSON double 손실 없이 복원
// 입력: value: canonical decimal string, output: 성공 시 기록할 값
// 출력: 정확한 int64 표현이면 true
[[nodiscard]] bool readMetadataInteger(const QJsonValue& value, std::int64_t& output)
{
    if (!value.isString())
    {
        return false;
    }
    bool valid = false;
    const auto number = value.toString().toLongLong(&valid);
    if (!valid || QString::number(number) != value.toString())
    {
        return false;
    }
    output = number;
    return true;
}

// 목적: UUID/hash hex를 잘못된 문자를 건너뛰지 않고 정확히 복원
// 입력: value: 2*N자리 hex string, output: 고정 크기 byte 배열
// 출력: 모든 문자가 유효하고 길이가 맞으면 true
template<std::size_t Size> [[nodiscard]] bool readHex(const QJsonValue& value, std::array<std::uint8_t, Size>& output)
{
    if (!value.isString() || value.toString().size() != static_cast<qsizetype>(Size * 2))
    {
        return false;
    }
    const auto encoded = value.toString().toLatin1();
    const auto bytes = QByteArray::fromHex(encoded);
    if (bytes.size() != static_cast<qsizetype>(Size) || bytes.toHex() != encoded.toLower())
    {
        return false;
    }
    std::copy(bytes.begin(), bytes.end(), output.begin());
    return true;
}

// 목적: 고정 크기 identity/hash를 canonical hex string으로 변환
// 입력: bytes: 보존할 byte 배열
// 출력: lowercase hex string
template<std::size_t Size> [[nodiscard]] QString encodeHex(const std::array<std::uint8_t, Size>& bytes)
{
    return QString::fromLatin1(
        QByteArray(reinterpret_cast<const char*>(bytes.data()), static_cast<qsizetype>(Size)).toHex());
}

// 목적: persisted source basis의 모든 field를 정확히 복원
// 입력: value: fingerprint/oriented geometry object, output: 복원할 basis
// 출력: field type과 geometry가 유효하면 true
[[nodiscard]] bool readBasis(const QJsonValue& value, types::LocalMaskSourceBasis& output)
{
    const auto object = value.toObject();
    std::array<std::uint8_t, 32> hash{};
    std::uint32_t orientation = 0;
    if (!value.isObject() ||
        !hasExactKeys(object,
                      {QStringLiteral("sizeBytes"),
                       QStringLiteral("modifiedAtMs"),
                       QStringLiteral("sha256"),
                       QStringLiteral("width"),
                       QStringLiteral("height"),
                       QStringLiteral("orientation")}) ||
        !readMetadataInteger(object.value(QStringLiteral("sizeBytes")), output.sizeBytes) ||
        !readMetadataInteger(object.value(QStringLiteral("modifiedAtMs")), output.modifiedAtMs) ||
        !readHex(object.value(QStringLiteral("sha256")), hash) ||
        !readExtent(object.value(QStringLiteral("width")), output.width) ||
        !readExtent(object.value(QStringLiteral("height")), output.height) ||
        !readExtent(object.value(QStringLiteral("orientation")), orientation) || orientation < 1 || orientation > 8)
    {
        return false;
    }
    output.orientation = static_cast<std::uint8_t>(orientation);
    output.sha256 = hash;
    return types::isValidLocalMaskSourceBasis(output);
}

// 목적: 두 known shape의 version-1 parameter를 복원
// 입력: object: kind가 이미 확인된 geometry object, output: 복원할 shape
// 출력: 정확한 field/type을 보유하면 true
[[nodiscard]] bool readGeometry(const QJsonObject& object, types::LocalMaskGeometry& output)
{
    if (object.value(QStringLiteral("kind")) == QStringLiteral("linear"))
    {
        types::LinearGradientMask linear;
        if (!hasExactKeys(
                object,
                {QStringLiteral("kind"), QStringLiteral("start"), QStringLiteral("end"), QStringLiteral("inverted")}) ||
            !object.value(QStringLiteral("inverted")).isBool() ||
            !readPoint(object.value(QStringLiteral("start")), linear.start) ||
            !readPoint(object.value(QStringLiteral("end")), linear.end))
        {
            return false;
        }
        linear.inverted = object.value(QStringLiteral("inverted")).toBool();
        output = linear;
    }
    else
    {
        types::RadialGradientMask radial;
        if (!hasExactKeys(object,
                          {QStringLiteral("kind"),
                           QStringLiteral("center"),
                           QStringLiteral("radiusX"),
                           QStringLiteral("radiusY"),
                           QStringLiteral("rotationRadians"),
                           QStringLiteral("feather"),
                           QStringLiteral("inverted")}) ||
            !object.value(QStringLiteral("inverted")).isBool() ||
            !readPoint(object.value(QStringLiteral("center")), radial.center) ||
            !readNumber(object.value(QStringLiteral("radiusX")), radial.radiusX) ||
            !readNumber(object.value(QStringLiteral("radiusY")), radial.radiusY) ||
            !readNumber(object.value(QStringLiteral("rotationRadians")), radial.rotationRadians) ||
            !readNumber(object.value(QStringLiteral("feather")), radial.feather))
        {
            return false;
        }
        radial.inverted = object.value(QStringLiteral("inverted")).toBool();
        output = radial;
    }
    return types::isValidLocalMaskGeometry(output);
}

// 목적: known geometry를 version-1 object로 변환
// 입력: geometry: validated source-fixed shape
// 출력: parameter를 보존하는 JSON object
[[nodiscard]] QJsonObject encodeGeometry(const types::LocalMaskGeometry& geometry)
{
    if (const auto* linear = std::get_if<types::LinearGradientMask>(&geometry))
    {
        return {{QStringLiteral("kind"), QStringLiteral("linear")},
                {QStringLiteral("start"), encodePoint(linear->start)},
                {QStringLiteral("end"), encodePoint(linear->end)},
                {QStringLiteral("inverted"), linear->inverted}};
    }
    const auto& radial = std::get<types::RadialGradientMask>(geometry);
    return {{QStringLiteral("kind"), QStringLiteral("radial")},
            {QStringLiteral("center"), encodePoint(radial.center)},
            {QStringLiteral("radiusX"), radial.radiusX},
            {QStringLiteral("radiusY"), radial.radiusY},
            {QStringLiteral("rotationRadians"), radial.rotationRadians},
            {QStringLiteral("feather"), radial.feather},
            {QStringLiteral("inverted"), radial.inverted}};
}

}  // namespace

CatalogLocalMaskEncodeResult encodeLocalMaskDocument(const types::LocalMaskDocument& document)
{
    if (develop::findLocalMaskDocumentValidationIssue(document).has_value())
    {
        return CatalogLocalMaskEncodeResult::failure(
            {types::ErrorCode::InvalidArgument, QStringLiteral("Local mask document is invalid.")});
    }
    QJsonValue basis(QJsonValue::Null);
    if (document.sourceBasis.has_value())
    {
        const auto& source = *document.sourceBasis;
        basis = QJsonObject{{QStringLiteral("sizeBytes"), QString::number(source.sizeBytes)},
                            {QStringLiteral("modifiedAtMs"), QString::number(source.modifiedAtMs)},
                            {QStringLiteral("sha256"), encodeHex(*source.sha256)},
                            {QStringLiteral("width"), static_cast<qint64>(source.width)},
                            {QStringLiteral("height"), static_cast<qint64>(source.height)},
                            {QStringLiteral("orientation"), source.orientation}};
    }
    QJsonArray masks;
    for (const auto& mask : document.masks)
    {
        masks.push_back(QJsonObject{{QStringLiteral("id"), encodeHex(mask.id.bytes)},
                                    {QStringLiteral("enabled"), mask.enabled},
                                    {QStringLiteral("geometry"), encodeGeometry(mask.geometry)},
                                    {QStringLiteral("exposureEv"), mask.exposureEv}});
    }
    return CatalogLocalMaskEncodeResult::success(
        QString::fromUtf8(QJsonDocument(QJsonObject{{QStringLiteral("version"), 1},
                                                    {QStringLiteral("sourceBasis"), basis},
                                                    {QStringLiteral("masks"), masks}})
                              .toJson(QJsonDocument::Compact)));
}

CatalogLocalMaskDecodeResult decodeLocalMaskDocument(const QString& json)
{
    const auto invalid = [] {
        return CatalogLocalMaskDecodeResult::failure(
            {types::ErrorCode::DatabaseError, QStringLiteral("Stored local mask document is malformed.")});
    };
    const auto unsupported = [] {
        return CatalogLocalMaskDecodeResult::failure(
            {types::ErrorCode::UnsupportedFormat, QStringLiteral("Stored local mask version or kind is unsupported.")});
    };
    const auto parsed = QJsonDocument::fromJson(json.toUtf8());
    const auto object = parsed.object();
    if (!parsed.isObject() ||
        !hasExactKeys(object, {QStringLiteral("version"), QStringLiteral("sourceBasis"), QStringLiteral("masks")}) ||
        !object.value(QStringLiteral("version")).isDouble() || !object.value(QStringLiteral("masks")).isArray())
    {
        return invalid();
    }
    if (object.value(QStringLiteral("version")).toDouble() != 1.0)
    {
        return unsupported();
    }
    types::LocalMaskDocument document;
    if (!object.value(QStringLiteral("sourceBasis")).isNull())
    {
        types::LocalMaskSourceBasis basis;
        if (!readBasis(object.value(QStringLiteral("sourceBasis")), basis))
        {
            return invalid();
        }
        document.sourceBasis = basis;
    }
    for (const auto& item : object.value(QStringLiteral("masks")).toArray())
    {
        const auto maskObject = item.toObject();
        const auto geometryObject = maskObject.value(QStringLiteral("geometry")).toObject();
        if (!item.isObject() ||
            !hasExactKeys(maskObject,
                          {QStringLiteral("id"),
                           QStringLiteral("enabled"),
                           QStringLiteral("geometry"),
                           QStringLiteral("exposureEv")}) ||
            !maskObject.value(QStringLiteral("enabled")).isBool() ||
            !geometryObject.value(QStringLiteral("kind")).isString())
        {
            return invalid();
        }
        const auto kind = geometryObject.value(QStringLiteral("kind")).toString();
        if (kind != QStringLiteral("linear") && kind != QStringLiteral("radial"))
        {
            return unsupported();
        }
        types::LocalExposureMask mask;
        double exposure = 0.0;
        if (!readHex(maskObject.value(QStringLiteral("id")), mask.id.bytes) ||
            !readGeometry(geometryObject, mask.geometry) ||
            !readNumber(maskObject.value(QStringLiteral("exposureEv")), exposure) ||
            std::abs(exposure) > std::numeric_limits<float>::max())
        {
            return invalid();
        }
        mask.exposureEv = static_cast<float>(exposure);
        mask.enabled = maskObject.value(QStringLiteral("enabled")).toBool();
        document.masks.push_back(std::move(mask));
    }
    return develop::findLocalMaskDocumentValidationIssue(document).has_value()
               ? invalid()
               : CatalogLocalMaskDecodeResult::success(std::move(document));
}

}  // namespace flexraw::core::catalog
