#pragma once
#include "common/device_snapshot.hpp"
#include "inspection/cycle/guidance.hpp"

namespace iv {
// Compare both across stable frames and again after the database commit.
// A complete ring and an open one can have exactly the same nominal size.
struct PartSignature {
    std::string spec;
    double angle=-1,opening=0;
    cv::Point2d start;
    std::optional<cv::Point2d> center;
    PartSignature()=default;
    explicit PartSignature(const Json& quality);
    explicit PartSignature(const Observation& ob):PartSignature(ob.quality) {}
    bool matches(const PartSignature& other) const;
};

// 只有采集时间严格递增的新帧参与计数。锁帧后，必须等提交回执才能重新清台。
class Cycle {
public:
    enum Action { Wait, Lock, Review, Conflict };
    explicit Cycle(const Json& gate,uint64_t initial=0,bool manualLoading=false);
    Action advance(const Frame& frame,const Observation& ob,const DeviceSnapshot& sampled);
    // Only the two accepted observations immediately before this lock.
    std::vector<AlignedPart> takeRimFrames();
    // 台架 NG 等待人工确认期间不开始新周期。确认后只接受连续的空台新帧。
    bool clearReject(const Frame& frame,const Observation& ob,const DeviceSnapshot& sampled,
                     const DeviceSnapshot& live,int64_t confirmedAt);
    void reset(int64_t after=0);
    State state() const { return state_; }
    bool waitingForLight() const { return recoveringLight_; }
    bool lightRecoveryExpired() const { return recoveryExpired_; }
    uint64_t number() const { return number_; }
    std::string hint() const;
private:
    int clearLimit,stableLimit,maxGap,timeout,mismatchTimeout;
    bool manual_,recoveringLight_=false,recoveryExpired_=false;
    int clear=0,stable=0;
    int64_t last=0,from=0,firstSingle=0,mismatch=0;
    std::string session,canSession;
    PartSignature stablePart;
    std::vector<AlignedPart> rimFrames;
    State state_=State::WaitClear;
    uint64_t number_=0,armedAt=0;
};
}
