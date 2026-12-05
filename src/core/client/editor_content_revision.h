#pragma once

#include <cstdint>

namespace flexraw::core::client
{

struct SessionDevelopRevision
{
    std::uint64_t value{0};

    bool operator==(const SessionDevelopRevision&) const = default;
};

struct PersistedDevelopRevision
{
    std::uint64_t value{0};

    bool operator==(const PersistedDevelopRevision&) const = default;
};

struct LocalMaskDocumentRevision
{
    std::uint64_t value{0};

    bool operator==(const LocalMaskDocumentRevision&) const = default;
};

// Target 생성 시 snapshot의 pair 전체를 복사합니다. develop은 snapshot.developRevision과 항상 같습니다.
struct EditorContentRevision
{
    SessionDevelopRevision develop;
    LocalMaskDocumentRevision localMasks;

    bool operator==(const EditorContentRevision&) const = default;
};

}  // namespace flexraw::core::client
