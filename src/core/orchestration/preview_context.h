#pragma once

#include "preview_contracts.h"

namespace flexraw::core::orchestration
{

// 목적: 현재 owner snapshot을 조회하지 않고 immutable request의 neutral context 구성
// 입력: 요청 당시 value와 owner가 발급한 request ID; 0은 submit 전 failure
// 출력: 같은 content/draft/source/role/sequence를 보존한 context
[[nodiscard]] inline client::PreviewCapturedContext capturePreviewContext(const PreviewRequest& request,
                                                                          types::RequestId requestId)
{
    const auto draft = request.photo.maskEditSessionId != 0
                           ? std::optional{client::PreviewDraftIdentity{request.photo.maskEditSessionId,
                                                                        request.photo.maskDraftRevision}}
                           : std::nullopt;
    return {{requestId},
            {request.photo.photoId.value},
            {request.sourceReadContext ? request.sourceReadContext->bindingToken : 0},
            {{static_cast<std::uint64_t>(request.photo.developRevision)},
             {static_cast<std::uint64_t>(request.photo.localMaskRevision)}},
            draft,
            request.role,
            {request.previewSequence}};
}

}  // namespace flexraw::core::orchestration
