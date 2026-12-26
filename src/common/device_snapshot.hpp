#pragma once
#include "common/types.hpp"

namespace iv {
// 周期判断只需采样值，离线回放无需包含硬件控制接口。
struct DeviceSnapshot {
    bool linked=false, roValid=false, inPlace=false, luxFresh=false, luxOk=false;
    bool pressed=false, industrial=false, greenVerified=false;
    uint64_t arrival=0, ack=0;
    int64_t arrivalMs=0, arrivalUs=0, mono=0;
    std::string session;
    std::optional<double> lux;
    std::string luxStatus="UNCONFIGURED";
    Json details=Json::object();
    bool available() const { return !industrial || (linked && roValid && luxOk); }
    // 以锁帧时的到位沿和光照会话为准，不能只比较当前 X1 电平。
    bool samePiece(const DeviceSnapshot& current) const;
    Json json() const;
};
} // namespace iv
