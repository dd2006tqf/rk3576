#pragma once
#include "common/types.hpp"
#include <array>
#include <deque>
#include <mutex>

struct can_frame;

namespace iv::device {
// 只保留最近一分钟。使用独立互斥锁，取出定长帧后在锁外编码诊断文件。
class Traffic {
    struct FrameLog {
        int64_t timeUs;
        uint32_t id;
        int flags;
        uint8_t dlc;
        bool sent;
        std::array<uint8_t,8> bytes;
    };
    struct Reading {
        int64_t timeUs;
        std::shared_ptr<const Json> data;
    };
    mutable std::mutex mutex;
    std::deque<FrameLog> frames;
    std::deque<Reading> readings;
    uint64_t lostFrames=0,lostReadings=0;
public:
    void frame(const can_frame& f,bool sent,int flags);
    void reading(Json sample);
    Json snapshot() const;
};
}
