#pragma once
#include "common/types.hpp"
#include <QString>

namespace iv {
QString decisionText(const Json& evidence);
QString cycleText(const Json& cycle);
} // namespace iv
