#include "devices/config.hpp"
#include "common/signals.hpp"
#include <arpa/inet.h>
#include <net/if.h>
#include <cmath>

namespace iv::device {
int number(const Json& j,const char* field,int lo,int hi) {
    if (j.contains(field) && j.at(field).is_number_integer() &&
        j.at(field)>=lo && j.at(field)<=hi) return j.at(field).get<int>();
    throw std::invalid_argument(std::string("设备参数缺失或超出范围 ")+field);
}
std::string str(const Json& j,const char* field) {
    if (j.contains(field) && j.at(field).is_string()) {
        auto v=j.at(field).get<std::string>();
        if (!v.empty() && v.find('\0')==std::string::npos) return v;
    }
    throw std::invalid_argument(std::string("设备参数缺失 ")+field);
}

CanConfig parseCan(const Json& io) {
    CanConfig config;
    config.interface=str(io,"interface");
    if(config.interface.size()>=IFNAMSIZ) throw std::invalid_argument("CAN 接口名称过长");
    config.node=number(io,"node",1,255);
    config.bitrate=number(io,"bitrate",1000,1000000);
    config.pollMs=number(io,"poll_ms",5,60);
    config.staleMs=number(io,"stale_ms",config.pollMs*3,300);
    if(io.contains("timeout_ms")) config.timeoutMs=number(io,"timeout_ms",1,config.staleMs/3);
    for(auto key:{"in_place_high","button_high"})
        if(!io.at(key).is_boolean())
            throw std::invalid_argument(std::string("CAN 开关配置无效 ")+key);
    config.invert=(io.at("in_place_high").get<bool>() ? 0 : signal::inPlace) |
                  (io.at("button_high").get<bool>() ? 0 : signal::acknowledge);
    return config;
}

TcpConfig parseTcp(const Json& tcp) {
    TcpConfig config;
    config.bindIp=str(tcp,"bind");
    in_addr addr{};
    if(inet_pton(AF_INET,config.bindIp.c_str(),&addr)!=1 || !addr.s_addr)
        throw std::invalid_argument("tcp.bind 必须指定本地 IPv4 地址");
    if(tcp.contains("allowed_client_ipv4")) config.allowedClient=str(tcp,"allowed_client_ipv4");
    config.port=number(tcp,"port",1,65535);
    config.unit=number(tcp,"unit",1,247);
    return config;
}

std::optional<LightConfig> parseLight(const Json& light,bool industrial) {
    if(!industrial && (!light.contains("protocol_file") || light.at("protocol_file").is_null()))
        return std::nullopt;
    LightConfig config;
    config.port=str(light,"port");
    config.pollMs=number(light,"poll_ms",50,60000);
    config.staleMs=number(light,"stale_ms",config.pollMs+1,industrial?2000:120000);
    if(light.contains("timeout_ms")) config.timeoutMs=number(light,"timeout_ms",1,config.pollMs);
    return config;
}

std::optional<LightLimits> parseLightLimits(const Json& light,bool industrial,
                                           double rangeMin,double rangeMax) {
    if(!industrial && (!light.contains("limits_lx") || light.at("limits_lx").is_null()))
        return std::nullopt;
    const auto& v=light.at("limits_lx");
    if(!v.is_array() || v.size()!=2 || !v[0].is_number() || !v[1].is_number())
        throw std::invalid_argument("照度窗口需要两个数值");
    const LightLimits limits{v[0].get<double>(),v[1].get<double>()};
    if(!std::isfinite(limits.low) || !std::isfinite(limits.high) ||
       !(rangeMin<=limits.low && limits.low<limits.high && limits.high<=rangeMax))
        throw std::invalid_argument("light.limits_lx 需要量程内递增的两个值");
    return limits;
}
} // namespace iv::device
