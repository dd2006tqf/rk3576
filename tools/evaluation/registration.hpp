#pragma once
#include "jobs.hpp"

namespace iv::jobs {
struct Registration {
    fs::path freeze,plan,preregister,protocol;
    std::string pin,protocolPin;
    // freeze 只登记。plan 仅在原登记目录取得一次执行权。
    bool prepare(const std::vector<Job>& jobs,const fs::path& out,Json& run) const;
};
}
