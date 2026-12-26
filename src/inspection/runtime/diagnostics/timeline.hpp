#pragma once
#include "common/types.hpp"
#include <deque>
#include <utility>

namespace iv {
// 由工位锁保护。只保留数值和标识，故障前后窗口共用同一份采样。
class StationTimeline {
    static constexpr int64_t historyMs=60000,clipMs=5000;
    struct Trigger { int64_t at; std::string key; };
    std::deque<std::pair<int64_t,Json>> samples;
    std::deque<Trigger> clips;
    Json range(int64_t from,int64_t through) const;
public:
    bool due(int64_t now) const { return samples.empty() || now-samples.back().first>=200; }
    void append(int64_t now,Json sample);
    Json recent(int64_t now) const { return range(now-historyMs,now); }
    bool clipsFull() const { return clips.size()>=16; }
    void trigger(int64_t now,const std::string& key) { clips.push_back({now,key}); }
    Json before(int64_t now) const { return range(now-clipMs,now); }
    std::optional<Json> takeFollowup(int64_t now,bool drain);
};
} // namespace iv
