#pragma once

#include "editor_client.h"

namespace flexraw::core::client
{

// Optional capability입니다. Processing과 mutation consumer가 모두 준비되기 전에는 Adapter에 주입하지 않습니다.
class IEditorRecipeClient
{
public:
    // 목적: concrete client 수명 종료
    // 입력: 없음
    // 출력: 없음
    virtual ~IEditorRecipeClient() = default;

    // 목적: accepted canonical projection에서 신규 또는 기존 mask draft 시작
    // 입력: photo/content/projection identity와 shape 종류 또는 기존 ID
    // 출력: committed recipe와 active draft가 포함된 snapshot 또는 오류
    [[nodiscard]] virtual EditorResult beginLocalMaskEdit(const BeginLocalMaskEditCommand& command) = 0;

    // 목적: active draft의 geometry/EV만 변경
    // 입력: session/projection/latest draft identity와 feature-scoped patch
    // 출력: Runtime-issued draft revision snapshot; history와 persistence는 불변
    [[nodiscard]] virtual EditorResult updateLocalMaskDraft(const UpdateLocalMaskDraftCommand& command) = 0;

    // 목적: 검증된 최신 draft를 정확히 한 history 단위로 확정
    // 입력: active session/base content/latest draft/projection identity
    // 출력: no-op 또는 한 번 확정된 aggregate snapshot
    [[nodiscard]] virtual EditorResult commitLocalMaskEdit(const CommitLocalMaskEditCommand& command) = 0;

    // 목적: active draft만 폐기
    // 입력: Runtime-issued session ID
    // 출력: committed recipe 불변 snapshot; 종료·반복 token은 Conflict
    [[nodiscard]] virtual EditorResult cancelLocalMaskEdit(std::uint64_t sessionId) = 0;

    // 목적: mask 활성 상태를 discrete history 단위로 변경
    // 입력: photo/content/mask identity와 enabled
    // 출력: no-op 또는 한 단계 변경 snapshot
    [[nodiscard]] virtual EditorResult setLocalMaskEnabled(const SetLocalMaskEnabledCommand& command) = 0;

    // 목적: 지정 mask를 삭제하고 마지막 삭제면 canonical empty로 복원
    // 입력: photo/content/mask identity
    // 출력: aggregate history와 dirty 상태를 포함한 snapshot
    [[nodiscard]] virtual EditorResult removeLocalMask(const RemoveLocalMaskCommand& command) = 0;

    // 목적: 전체 mask 순서를 중복 없는 permutation으로 변경
    // 입력: photo/content identity와 전체 stable ID 목록
    // 출력: no-op 또는 한 단계 변경 snapshot
    [[nodiscard]] virtual EditorResult reorderLocalMasks(const ReorderLocalMasksCommand& command) = 0;

    // 목적: global/local을 공유하는 history의 한 단계를 되돌림
    // 입력: photo/content identity
    // 출력: 전체 recipe가 보이는 updated Editor snapshot
    [[nodiscard]] virtual EditorResult undoEditor(const EditorRecipeCommandTarget& target) = 0;

    // 목적: aggregate history의 한 단계를 재적용
    // 입력: photo/content identity
    // 출력: 전체 recipe가 보이는 updated Editor snapshot
    [[nodiscard]] virtual EditorResult redoEditor(const EditorRecipeCommandTarget& target) = 0;
};

}  // namespace flexraw::core::client
