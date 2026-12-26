#pragma once
#include "common/types.hpp"
#include <functional>

namespace iv {
// 实物证据只在装载设备时读取。每一件仍须单独满足实时放行条件。
struct GreenPermit {
    bool requested=false,allowed=false;
    // Operator-observed bench lamp. Never reported as a verified permit.
    bool benchPulse=false;
    static constexpr int pulseMs=2000;
    int64_t verifiedMs=0;
    std::string reason,recordSha256;
    Json measurements=Json::object();
    Json summary() const;
};

GreenPermit readGreenPermit(const Json& cfg);
Json greenPermitTemplate(const Json& cfg);

// 现场照片、抓帧和视频仅在明确允许随包分发时复制。新包始终没有实体输出许可。
using CopyPermitFile=std::function<void(const fs::path&,const fs::path&,const std::string&)>;
void packageGreenPermit(Json& cfg,const CopyPermitFile& copy);
}
