#pragma once
#include "common/config.hpp"

namespace iv {
// 供后台按需采集。只读取系统公布的接口信息，不打开串口，不收发现场报文。
Json canLinkInfo(const std::string& name);
Json boardInventory(const Json& config);
}
