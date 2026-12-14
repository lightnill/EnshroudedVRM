#pragma once
#include "mtoon_policy.hpp"
namespace evrm {
inline vrm::MToonCullMode mtoon_outline_cull(const vrm::MToonMaterial& m)noexcept{
    return m.version==vrm::MToonVersion::Vrm0?m.outline_cull_mode:vrm::MToonCullMode::Front;
}
}
