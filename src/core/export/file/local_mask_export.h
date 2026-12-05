#pragma once

#include "develop_recipe.h"
#include "export.h"
#include "file_types.h"
#include "source_read_binding.h"

namespace flexraw::core::export_
{

// 목적: 캡처한 source baseline의 path/metadata와 필요할 때 실제 SHA-256를 확인
// 입력: source locator, Catalog binding, cooperative token과 hash 검사 여부
// 출력: 검증 성공 또는 source 변경/취소/read 오류
[[nodiscard]] RasterExportResult validateLocalMaskExportSource(const QString& path,
                                                               const types::SourceReadBinding& binding,
                                                               const types::CancellationToken* cancellationToken,
                                                               bool verifyHash);

// 목적: 검증된 전체 recipe를 native RAW/raster 계산과 기존 저장 경로에 전달
// 입력: immutable source/recipe/binding과 출력 설정
// 출력: 마스크가 적용된 atomic artifact 또는 typed 오류
[[nodiscard]] RasterExportResult writeLocalMaskImage(const types::FileDescriptor& source,
                                                     const types::DevelopRecipe& recipe,
                                                     const types::SourceReadBinding& binding,
                                                     const QString& outputPath,
                                                     const RasterExportOptions& options,
                                                     const types::CancellationToken* cancellationToken,
                                                     const export_::qt_adapter::DevelopComputeRunner& compute = {});

}  // namespace flexraw::core::export_
