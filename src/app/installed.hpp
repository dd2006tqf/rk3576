#pragma once
#include "release/distribution.hpp"

namespace iv {
// 仅管理安装到 releases/<id> 的正式进程，直接开发运行仍接受原来的配方参数。
class Installed {
    deployment::Layout site;
    std::unique_ptr<deployment::Lock> lease;
    fs::path selected;
    Json active,start;
    std::string actor;
    Json lifecycle(const std::string& action) const;
public:
    explicit Installed(fs::path config);
    const fs::path& recipe() const {return selected;}
    Json identity() const;
    void started();
    void stopped(int status);
    void failed(const std::string& error);
};
}
