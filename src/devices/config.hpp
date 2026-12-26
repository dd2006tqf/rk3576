#pragma once
#include "common/types.hpp"

namespace iv::device {
// 预检与运行时共用参数边界。这里只解析数据，不加载协议文件或打开设备。
struct CanConfig {
    std::string interface;
    int node=0, bitrate=0, invert=0;
    int pollMs=20, staleMs=300, timeoutMs=15;
};
struct TcpConfig {
    std::string bindIp, allowedClient;
    int port=1502, unit=1;
};
struct LightConfig {
    std::string port;
    int pollMs=500, staleMs=2000, timeoutMs=250;
};
struct LightLimits {
    double low, high;
};

int number(const Json& j,const char* field,int lo,int hi);
std::string str(const Json& j,const char* field);
CanConfig parseCan(const Json& io);
TcpConfig parseTcp(const Json& tcp);
std::optional<LightConfig> parseLight(const Json& light,bool industrial);
std::optional<LightLimits> parseLightLimits(const Json& light,bool industrial,
                                           double rangeMin,double rangeMax);
} // namespace iv::device
