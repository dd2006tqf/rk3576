#pragma once
#include "common/types.hpp"

namespace iv {
// 只记录系统主动提供的数值。缺测项在导出中保持 null。
Json resources(const fs::path& root);
Json processSample(const fs::path& root);

// 复核与导出分别计数。请求、完成回调和取消均由工位锁保护。
class RequestActivity {
    uint64_t pending=0,peak=0,completed=0,failed=0,cancelled=0,retries=0;
    std::string lastFailure;
public:
    const char* const failureEvent;
    explicit RequestActivity(const char* code):failureEvent(code) {}
    void begin(const std::string& key);
    void finish(const std::string& key,bool success);
    void cancel() { ++cancelled; }
    Json status() const;
};

// 只累加同一相机会话内的相邻出帧间隔。回放使用原始帧偏移，暂停不计时。
struct CaptureTime {
    uint64_t frames=0,sessions=0,gaps=0;
    int64_t observedMs=0,gapMs=0,last=0;
    std::string session;
    void add(const std::string& id,int64_t timestamp,int timeout);
    Json snapshot(bool playback) const;
};
}
