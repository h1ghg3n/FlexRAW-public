#pragma once

#include "photo_identity.h"

namespace flexraw::core::types
{

// Qt compatibility 내부의 immutable read baseline이며 별도 검증 authority가 아닙니다.
struct SourceReadBinding
{
    QString sourcePath;
    SourceFingerprint fingerprint;

    // 목적: 같은 locator와 검증 baseline인지 값으로 비교
    // 입력: 비교할 source binding
    // 출력: path/size/mtime/hash가 모두 같으면 true
    bool operator==(const SourceReadBinding& other) const noexcept
    {
        return sourcePath == other.sourcePath && fingerprint.sizeBytes == other.fingerprint.sizeBytes &&
               fingerprint.modifiedAtMs == other.fingerprint.modifiedAtMs &&
               fingerprint.sha256 == other.fingerprint.sha256;
    }
};

}  // namespace flexraw::core::types
