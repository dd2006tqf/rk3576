#pragma once
#include "inspection/engine/engine.hpp"

namespace iv {
// 运行中的整包和主配方分开保存。确认恢复后切换的备用包仅作用于本次运行。
struct RuntimeBackend {
    std::unique_ptr<Engine> model;
    Json recipe;
    Json status;
};
RuntimeBackend loadBackend(const Json& primary,const std::string& fallbackReason={});
}
