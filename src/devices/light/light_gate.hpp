#pragma once
#include <cstdint>
#include "devices/config.hpp"

namespace iv::device {
// 采样时刻为 0 表示缺测。照度已经由传感器协议解码并排除无效读数。
struct LightGate {bool fresh,within;};
inline LightGate lightGate(int64_t now,int64_t sampled,const std::optional<double>& lux,
                           int stale,const std::optional<LightLimits>& limits) {
    bool fresh=lux && sampled>0 && sampled<=now && now-sampled<stale;
    return {fresh,fresh && limits && *lux>=limits->low && *lux<=limits->high};
}
inline const char* lightStatus(bool monitor,bool fresh,bool within,bool limits,int64_t now,
                               int64_t start,int stale,int64_t sampled) {
    if(!monitor) return "UNCONFIGURED";
    if(!fresh) return !sampled && now-start<stale?"WAITING":"STALE";
    if(!limits) return "NO_LIMITS";
    return within?"OK":"OUT_OF_RANGE";
}
}
