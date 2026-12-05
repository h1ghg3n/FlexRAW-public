#pragma once

#include <functional>

#include <QImage>

#include "error.h"
#include "result.h"

namespace flexraw::core::export_::qt_adapter
{

// Qt file compatibility seam이며 reusable Engine의 execution contract가 아닙니다.
using DevelopComputeResult = types::Result<QImage, types::CoreError>;
using DevelopComputeWork = std::function<DevelopComputeResult(int)>;
using DevelopComputeRunner = std::function<DevelopComputeResult(const DevelopComputeWork&)>;

// 목적: Runtime이 제공한 계산 구간 실행 또는 기존 단일 grant 경로 유지
// 입력: runner — 동기 호출 동안만 빌린 authority callback, work — geometry/Develop 계산
// 출력: 계산 완료 결과; runner가 반환한 뒤에는 CPU lease를 보유하지 않음
[[nodiscard]] inline DevelopComputeResult runDevelopCompute(const DevelopComputeRunner& runner,
                                                            const DevelopComputeWork& work)
{
    return runner ? runner(work) : work(1);
}

}  // namespace flexraw::core::export_::qt_adapter
