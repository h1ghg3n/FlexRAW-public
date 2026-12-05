#include "local_mask_document.h"

#include <cmath>
#include <set>

namespace flexraw::core::develop
{

std::optional<LocalMaskDocumentValidationIssue> findLocalMaskDocumentValidationIssue(
    const types::LocalMaskDocument& document)
{
    if (document.masks.empty())
    {
        return document.sourceBasis.has_value() ? std::optional{LocalMaskDocumentValidationIssue::NonCanonicalEmpty}
                                                : std::nullopt;
    }
    if (!document.sourceBasis.has_value() || !types::isValidLocalMaskSourceBasis(*document.sourceBasis))
    {
        return LocalMaskDocumentValidationIssue::InvalidSourceBasis;
    }
    std::set<types::LocalMaskId> identities;
    for (const auto& mask : document.masks)
    {
        if (!types::isValidLocalMaskId(mask.id))
        {
            return LocalMaskDocumentValidationIssue::InvalidMaskId;
        }
        if (!identities.insert(mask.id).second)
        {
            return LocalMaskDocumentValidationIssue::DuplicateMaskId;
        }
        if (!types::isValidLocalMaskGeometry(mask.geometry))
        {
            return LocalMaskDocumentValidationIssue::InvalidGeometry;
        }
        if (!std::isfinite(mask.exposureEv))
        {
            return LocalMaskDocumentValidationIssue::InvalidExposure;
        }
    }
    return std::nullopt;
}

}  // namespace flexraw::core::develop
