#pragma once
#include "common/types.hpp"

namespace iv {
Json measureLighting(const cv::Mat& bgr,const Json& metadata,bool focus=false);
Json saveLighting(const Frame& frame,const Json& cfg,const Json& metadata,const Json& devices);

// 一个实例只对应一次固定选区、先升后降的照度复测。仅由采集任务串行使用。
class LightingSweep {
    fs::path root,step;
    Json recipe,regions,baseline,criteria,rows=Json::array(),current;
    int64_t started=0,firstLight=0,firstImage=0,lastLight=0,lastImage=0;
    uint64_t lastRead=0,lastSeq=0;
    int poll=0,maxGap=0;
    Json candidate() const;
public:
    static constexpr int durationMs=30000;
    LightingSweep(const Frame& reference,Json metadata,Json cfg,Json limits);
    void begin();
    int observe(const Frame& frame,const Json& devices,const Json& cfg);
    Json finish();
    void abort(const std::string& reason,const Json& devices) const;
    const fs::path& path() const {return root;}
};
}
