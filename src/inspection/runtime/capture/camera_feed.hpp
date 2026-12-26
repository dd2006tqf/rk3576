#pragma once
#include "inspection/runtime/diagnostics/telemetry.hpp"
#include "inspection/station.hpp"
#include <utility>

namespace iv {
// 工位锁内交接最新一帧。取走或丢弃待处理帧不影响界面预览。
class CameraFeed {
    using FramePtr=std::shared_ptr<const Frame>;
    View& view;
    FramePtr latest;
    CaptureTime timing;
    int64_t lastCapture=0;
public:
    explicit CameraFeed(View& v):view(v) {}
    void publish(FramePtr frame,int64_t sourceMs,int timeout);
    void stageRecovery(const Frame& frame);
    void reset();
    bool hasFrame() const { return bool(latest); }
    FramePtr takeFrame() { return std::exchange(latest,FramePtr{}); }
    void discardFrame() { latest.reset(); }
    int64_t lastFrameMs() const { return lastCapture; }
    Json status(bool replaying) const { return timing.snapshot(replaying); }
    std::string error;
    bool ended=false;
};
} // namespace iv
