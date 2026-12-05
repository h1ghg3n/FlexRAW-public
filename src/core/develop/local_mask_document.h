#pragma once

#include <optional>

#include "local_mask.h"

namespace flexraw::core::develop
{

enum class LocalMaskDocumentValidationIssue
{
    NonCanonicalEmpty,
    InvalidSourceBasis,
    InvalidMaskId,
    DuplicateMaskId,
    InvalidGeometry,
    InvalidExposure,
};

// 목적: local document의 source basis, UUID와 모든 mask parameter를 검증
// 입력: document: source-fixed mask 목록; disabled/0 EV 항목도 보존·검증
// 출력: 첫 validation issue 또는 유효하면 빈 값
[[nodiscard]] std::optional<LocalMaskDocumentValidationIssue> findLocalMaskDocumentValidationIssue(
    const types::LocalMaskDocument& document);

}  // namespace flexraw::core::develop
