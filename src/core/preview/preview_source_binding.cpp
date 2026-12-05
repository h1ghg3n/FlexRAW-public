#include "preview_source_binding.h"

#include <utility>

#include <QDateTime>
#include <QDir>
#include <QFileInfo>

namespace flexraw::core::preview
{

// 목적: 검증된 source baseline을 normalized absolute locator에 묶음
// 입력: source path와 기존 Catalog fingerprint
// 출력: 유효한 binding 또는 빈 값
std::optional<PreviewSourceBinding> capturePreviewSourceBinding(const QString& sourcePath,
                                                                const types::SourceFingerprint& fingerprint)
{
    if (sourcePath.isEmpty())
    {
        return std::nullopt;
    }
    PreviewSourceBinding binding{QDir::cleanPath(QFileInfo(sourcePath).absoluteFilePath()), fingerprint};
    return isValidPreviewSourceBinding(binding) ? std::optional{std::move(binding)} : std::nullopt;
}

// 목적: fully populated source binding의 value invariant 검증
// 입력: path와 metadata/hash
// 출력: 지원하는 완전한 baseline이면 true
bool isValidPreviewSourceBinding(const PreviewSourceBinding& binding) noexcept
{
    return !binding.sourcePath.isEmpty() && QDir::isAbsolutePath(binding.sourcePath) &&
           types::isValidSourceFingerprint(binding.fingerprint) && types::hasSourceContentHash(binding.fingerprint);
}

// 목적: read/cache admission에서 baseline metadata와 locator를 검증
// 입력: source path와 optional captured binding
// 출력: 성공 또는 typed validation/conflict
PreviewSourceBindingResult validatePreviewSourceBinding(const QString& sourcePath,
                                                        const std::optional<PreviewSourceBinding>& binding)
{
    if (!binding)
    {
        return PreviewSourceBindingResult::success({});
    }
    if (!isValidPreviewSourceBinding(*binding))
    {
        return PreviewSourceBindingResult::failure(
            {types::ErrorCode::InvalidArgument, QStringLiteral("Preview source binding is invalid.")});
    }
    const QFileInfo observed(sourcePath);
    if (QDir::cleanPath(observed.absoluteFilePath()) != binding->sourcePath || !observed.exists() ||
        !observed.isFile() || observed.size() != binding->fingerprint.sizeBytes ||
        observed.lastModified().toMSecsSinceEpoch() != binding->fingerprint.modifiedAtMs)
    {
        return PreviewSourceBindingResult::failure(
            {types::ErrorCode::Conflict, QStringLiteral("Preview source changed after request capture.")});
    }
    return PreviewSourceBindingResult::success({});
}

}  // namespace flexraw::core::preview
