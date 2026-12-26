#include "camera/source_detail.hpp"
#include "common/config.hpp"

namespace iv {
std::unique_ptr<Source> openSource(const Json& cfg,const fs::path& replay) {
    if(replay.empty()) return source_detail::openUvc(cfg);
    if(industrial(cfg)) throw std::runtime_error("离线输入禁止驱动现场设备");
    return source_detail::openReplay(replay);
}
} // namespace iv
