#pragma once
#include "inspection/station.hpp"
#include "inspection/runtime/diagnostics/health.hpp"
#include "common/worker.hpp"

namespace iv {
// 连拍与试拍由工位锁保护。诊断窗口独立加锁，仅缓存出队信息，不保留视频帧。
class CaptureSession {
    using FramePtr=std::shared_ptr<const Frame>;
    View& v;
    std::mutex& mu;
    Health& health;
    Worker& writer;
    std::vector<FramePtr> series;
    fs::path seriesPath;
    struct Entry {
        std::shared_ptr<const Json> data;
        int preview=-1;
        uint64_t copies=0,bytes=0;
    };
    std::mutex traceMutex;
    std::deque<Entry> recent;
    uint64_t discarded=0;
public:
    CaptureSession(View& view,std::mutex& lock,Health& h,Worker& w):v(view),mu(lock),health(h),writer(w) {}
    void trial(const Json& cfg,std::string part);
    void burst(const Json& cfg,bool emptyTable,std::string part);
    void collect(const FramePtr& frame,const Json& cfg,bool interrupted);
    void capture(const Json& data);
    void previewed(const Frame& frame);
    Json exportFrames(const std::string& run,const fs::path& file);
};
}
