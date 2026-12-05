#pragma once

#include "develop_params.h"
#include "local_mask.h"

namespace flexraw::core::types
{

struct DevelopRecipe
{
    DevelopParams params;
    LocalMaskDocument localMasks;

    bool operator==(const DevelopRecipe&) const = default;
};

}  // namespace flexraw::core::types
