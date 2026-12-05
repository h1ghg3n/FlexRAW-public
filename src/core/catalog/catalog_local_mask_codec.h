#pragma once

#include <QString>

#include "error.h"
#include "local_mask.h"
#include "result.h"

namespace flexraw::core::catalog
{

using CatalogLocalMaskDecodeResult = types::Result<types::LocalMaskDocument, types::CoreError>;
using CatalogLocalMaskEncodeResult = types::Result<QString, types::CoreError>;

// 목적: validated local document를 versioned Catalog JSON으로 직렬화
// 입력: document: source-fixed geometry와 stable mask ID 목록
// 출력: 손실 없는 JSON 또는 InvalidArgument; global/preset JSON은 변경하지 않음
[[nodiscard]] CatalogLocalMaskEncodeResult encodeLocalMaskDocument(const types::LocalMaskDocument& document);

// 목적: Catalog local JSON을 strict version/kind/field validation으로 복원
// 입력: json: local_masks_json column의 전체 값
// 출력: local document, malformed DatabaseError 또는 unknown version/kind UnsupportedFormat
[[nodiscard]] CatalogLocalMaskDecodeResult decodeLocalMaskDocument(const QString& json);

}  // namespace flexraw::core::catalog
