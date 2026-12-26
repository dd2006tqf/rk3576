#pragma once
#include "common/types.hpp"

namespace iv {
// Includes the imaging inputs shared by the rule and feature packages.
Json visionBinding(const Json& cfg);
// A selected profile binds a standalone pixel template. The station itself
// always keeps the original camera, background, I/O and storage settings.
Json specRecipe(const Json& cfg,const Json& spec);
} // namespace iv
