#include "develop_history.h"

#include <utility>

namespace flexraw::core::history
{

types::DevelopRecipe DevelopHistory::selectRecipe(const QString& photoKey, const types::DevelopRecipe& initialRecipe)
{
    auto state = m_photoHistories.find(photoKey);
    if (state == m_photoHistories.end())
    {
        PhotoHistory initial;
        initial.recipe = initialRecipe;
        state = m_photoHistories.insert(photoKey, std::move(initial));
    }
    return state->recipe;
}

types::DevelopRecipe DevelopHistory::currentRecipe(const QString& photoKey) const
{
    const auto state = m_photoHistories.constFind(photoKey);
    return state == m_photoHistories.cend() ? types::DevelopRecipe{} : state->recipe;
}

bool DevelopHistory::updateRecipe(const QString& photoKey, const types::DevelopRecipe& recipe)
{
    PhotoHistory& state = stateFor(photoKey);
    if (state.recipe == recipe)
    {
        return false;
    }
    if (!state.editInProgress || !state.editRecorded)
    {
        state.undoStack.push_back(state.recipe);
        state.redoStack.clear();
        state.editRecorded = state.editInProgress;
    }
    if (state.recipe.params != recipe.params)
    {
        ++state.revision;
    }
    if (state.recipe.localMasks != recipe.localMasks)
    {
        ++state.localRevision;
    }
    state.recipe = recipe;
    return true;
}

void DevelopHistory::restoreRecipe(PhotoHistory& state,
                                   QVector<types::DevelopRecipe>& from,
                                   QVector<types::DevelopRecipe>& to)
{
    const auto previous = state.recipe;
    to.push_back(previous);
    state.recipe = from.takeLast();
    const bool localChanged = previous.localMasks != state.recipe.localMasks;
    if (previous.params != state.recipe.params || !localChanged)
    {
        ++state.revision;
    }
    if (localChanged)
    {
        ++state.localRevision;
    }
}

std::optional<types::DevelopRecipe> DevelopHistory::undoRecipe(const QString& photoKey)
{
    auto& state = stateFor(photoKey);
    endEdit(photoKey);
    if (state.undoStack.isEmpty())
    {
        return std::nullopt;
    }
    restoreRecipe(state, state.undoStack, state.redoStack);
    return state.recipe;
}

std::optional<types::DevelopRecipe> DevelopHistory::redoRecipe(const QString& photoKey)
{
    auto& state = stateFor(photoKey);
    endEdit(photoKey);
    if (state.redoStack.isEmpty())
    {
        return std::nullopt;
    }
    restoreRecipe(state, state.redoStack, state.undoStack);
    return state.recipe;
}

bool DevelopHistory::canUndoGlobal(const QString& photoKey) const
{
    const auto state = m_photoHistories.constFind(photoKey);
    return state != m_photoHistories.cend() && !state->undoStack.isEmpty() &&
           state->undoStack.constLast().localMasks == state->recipe.localMasks;
}

bool DevelopHistory::canRedoGlobal(const QString& photoKey) const
{
    const auto state = m_photoHistories.constFind(photoKey);
    return state != m_photoHistories.cend() && !state->redoStack.isEmpty() &&
           state->redoStack.constLast().localMasks == state->recipe.localMasks;
}

types::DevelopRevision DevelopHistory::localRevision(const QString& photoKey) const
{
    const auto state = m_photoHistories.constFind(photoKey);
    return state == m_photoHistories.cend() ? 0 : state->localRevision;
}

// 목적: 지정 사진의 현재 develop 상태를 반환하고 없으면 기본값으로 초기화
// 입력: photoPath: 사진별 history를 구분할 정규화된 파일 경로
// 출력: 현재 DevelopParams 값
types::DevelopParams DevelopHistory::selectPhoto(const QString& photoPath)
{
    return selectPhoto(photoPath, {});
}

// 목적: 지정 사진의 history를 저장된 develop state로 최초 초기화하고 현재 값 반환
// 입력: photoKey: 사진별 history identity, initialParams: history가 없을 때 사용할 persisted baseline
// 출력: 기존 session 값 또는 새로 초기화된 DevelopParams 값
types::DevelopParams DevelopHistory::selectPhoto(const QString& photoKey, const types::DevelopParams& initialParams)
{
    auto state = m_photoHistories.find(photoKey);

    if (state == m_photoHistories.end())
    {
        PhotoHistory initialState;
        initialState.recipe.params = initialParams;
        state = m_photoHistories.insert(photoKey, std::move(initialState));
    }

    return state->recipe.params;
}

// 목적: 연속된 UI 조작을 하나의 undo 단계로 시작
// 입력: photoPath: 조작을 시작할 사진 경로
// 출력: 없음
void DevelopHistory::beginEdit(const QString& photoPath)
{
    PhotoHistory& state = stateFor(photoPath);
    state.editInProgress = true;
    state.editRecorded = false;
}

// 목적: 사진의 현재 develop 상태를 갱신하고 필요한 undo 기준점을 기록
// 입력: photoPath: 갱신할 사진 경로, params: 새 develop parameter 값
// 출력: 변경이 적용되면 true
bool DevelopHistory::update(const QString& photoPath, const types::DevelopParams& params)
{
    auto recipe = stateFor(photoPath).recipe;
    recipe.params = params;
    return updateRecipe(photoPath, recipe);
}

// 목적: 현재 연속 UI 조작을 마쳐 다음 조작을 별도 undo 단계로 분리
// 입력: photoPath: 조작을 끝낼 사진 경로
// 출력: 없음
void DevelopHistory::endEdit(const QString& photoPath)
{
    PhotoHistory& state = stateFor(photoPath);
    state.editInProgress = false;
    state.editRecorded = false;
}

// 목적: 사진의 마지막 develop 변경을 되돌린 상태 반환
// 입력: photoPath: undo할 사진 경로
// 출력: 되돌린 DevelopParams 또는 가능한 undo가 없으면 빈 값
std::optional<types::DevelopParams> DevelopHistory::undo(const QString& photoPath)
{
    PhotoHistory& state = stateFor(photoPath);
    endEdit(photoPath);

    if (!canUndoGlobal(photoPath))
    {
        return std::nullopt;
    }

    restoreRecipe(state, state.undoStack, state.redoStack);
    return state.recipe.params;
}

// 목적: 사진의 마지막으로 되돌린 develop 변경을 다시 적용한 상태 반환
// 입력: photoPath: redo할 사진 경로
// 출력: 다시 적용한 DevelopParams 또는 가능한 redo가 없으면 빈 값
std::optional<types::DevelopParams> DevelopHistory::redo(const QString& photoPath)
{
    PhotoHistory& state = stateFor(photoPath);
    endEdit(photoPath);

    if (!canRedoGlobal(photoPath))
    {
        return std::nullopt;
    }

    restoreRecipe(state, state.redoStack, state.undoStack);
    return state.recipe.params;
}

// 목적: 사진에 적용 가능한 undo 단계 존재 여부 확인
// 입력: photoPath: 확인할 사진 경로
// 출력: undo 가능 여부
bool DevelopHistory::canUndo(const QString& photoPath) const
{
    const auto state = m_photoHistories.constFind(photoPath);
    return state != m_photoHistories.cend() && !state->undoStack.isEmpty();
}

// 목적: 사진에 적용 가능한 redo 단계 존재 여부 확인
// 입력: photoPath: 확인할 사진 경로
// 출력: redo 가능 여부
bool DevelopHistory::canRedo(const QString& photoPath) const
{
    const auto state = m_photoHistories.constFind(photoPath);
    return state != m_photoHistories.cend() && !state->redoStack.isEmpty();
}

// 목적: 지정 사진의 현재 develop state revision 반환
// 입력: photoPath: revision을 확인할 사진 경로
// 출력: 사진별 단조 증가 DevelopRevision, history가 없으면 0
types::DevelopRevision DevelopHistory::revision(const QString& photoPath) const
{
    const auto state = m_photoHistories.constFind(photoPath);
    return state == m_photoHistories.cend() ? 0 : state->revision;
}

// 목적: 지정 사진의 session-local develop state와 undo/redo history 폐기
// 입력: photoPath: 폐기할 사진별 history identity
// 출력: 없음; 다른 사진 history는 유지
void DevelopHistory::discardPhoto(const QString& photoPath)
{
    m_photoHistories.remove(photoPath);
}

// 목적: 사진 경로의 history state를 반환하고 없으면 생성
// 입력: photoPath: history를 조회할 사진 경로
// 출력: 해당 사진의 수정 가능한 history state
DevelopHistory::PhotoHistory& DevelopHistory::stateFor(const QString& photoPath)
{
    return m_photoHistories[photoPath];
}

}  // namespace flexraw::core::history
