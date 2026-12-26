#pragma once
#include "common/types.hpp"

namespace iv {
std::string captureHeader();
std::string captureRow(const std::string& run,const Json& capture);
}
