#pragma once

#include <optional>
#include <variant>

#include "error.h"
#include "photo_identity.h"
#include "result.h"
#include "source_read_binding.h"

namespace flexraw::core::preview
{

using PreviewSourceBinding = types::SourceReadBinding;

// 목적: 기존 검증 hash가 있는 source만 immutable Preview baseline으로 변환
// 입력: locator와 Catalog fingerprint; 새 파일 hash를 계산하지 않음
// 출력: absolute locator와 완전한 baseline 또는 빈 값
[[nodiscard]] std::optional<PreviewSourceBinding> capturePreviewSourceBinding(
    const QString& sourcePath, const types::SourceFingerprint& fingerprint);

// 목적: binding의 형태가 정확한 path/metadata/hash를 표현하는지 확인
// 입력: immutable baseline
// 출력: 양립 가능한 metadata와 SHA-256가 있으면 true
[[nodiscard]] bool isValidPreviewSourceBinding(const PreviewSourceBinding& binding) noexcept;

using PreviewSourceBindingResult = types::Result<std::monostate, types::CoreError>;

// 목적: 기존 metadata fast path로 read 전후 원본이 캡처한 baseline과 같은지 검사
// 입력: 실제 locator와 optional baseline; unbound는 기존 legacy 처리를 유지
// 출력: 성공 또는 invalid baseline/source 변경 오류; 새 content hash는 계산하지 않음
[[nodiscard]] PreviewSourceBindingResult validatePreviewSourceBinding(
    const QString& sourcePath, const std::optional<PreviewSourceBinding>& binding);

}  // namespace flexraw::core::preview
