#include "devices/traffic.hpp"
#include <linux/can.h>
#include <algorithm>

namespace iv::device {
namespace {
constexpr int64_t window=60000000;
template<typename T> void retain(std::deque<T>& items,size_t max,uint64_t& lost) {
    auto start=items.back().timeUs-window;
    while(items.front().timeUs<start) items.pop_front();
    if(items.size()>max) {items.pop_front();++lost;}
}
}
void Traffic::frame(const can_frame& f,bool sent,int flags) {
    FrameLog item{monoUs(),f.can_id,flags,f.can_dlc,sent,{}};
    std::copy_n(f.data,item.bytes.size(),item.bytes.begin());
    std::lock_guard<std::mutex> guard(mutex);
    frames.push_back(item);
    retain(frames,26000,lostFrames);
}
void Traffic::reading(Json sample) {
    Reading item{monoUs(),std::make_shared<const Json>(std::move(sample))};
    std::lock_guard<std::mutex> guard(mutex);
    readings.push_back(std::move(item));
    retain(readings,1300,lostReadings);
}
Json Traffic::snapshot() const {
    std::deque<FrameLog> traces;
    std::deque<Reading> samples;
    uint64_t drops=0,skipped=0;
    int64_t end=0;
    {
        std::lock_guard<std::mutex> guard(mutex);
        end=monoUs();
        traces=frames;
        samples=readings;
        drops=lostFrames;
        skipped=lostReadings;
    }
    Json output={{"end_mono_us",end},{"window_ms",window/1000},
                 {"can_overflow_total",drops},{"rtu_overflow_total",skipped},
                 {"can",Json::array()},{"rtu",Json::array()}};
    for(const auto& f:traces) {
        if(f.timeUs<end-window) continue;
        output["can"].push_back({{"mono_us",f.timeUs},{"dir",f.sent?"TX":"RX"},
            {"can_id",f.id},{"dlc",int(f.dlc)},{"bytes",f.bytes},{"msg_flags",f.flags}});
    }
    for(const auto& r:samples) {
        if(r.timeUs<end-window) continue;
        auto row=*r.data;
        row["mono_us"]=r.timeUs;
        output["rtu"].push_back(std::move(row));
    }
    return output;
}
}
