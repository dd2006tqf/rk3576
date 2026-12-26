#pragma once
#include "common/types.hpp"

namespace iv {
// Zero ticks uses native AE. The default setting restores the desk recipe.
// Positive ticks select a 100 us shutter and an absolute UVC brightness.
struct FaceSetting {
    int ticks=0;
    int brightness=0;
    bool backlightOff=false;
    bool operator==(const FaceSetting& s) const {
        return ticks==s.ticks && brightness==s.brightness && backlightOff==s.backlightOff;
    }
    bool operator!=(const FaceSetting& s) const { return !(*this==s); }
};

class FaceExposure {
public:
    FaceSetting target() const { return setting; }
    bool adjusting() const { return searching || restoring; }
    bool blocked() const { return exhausted || unavailable; }
    bool active() const { return setting!=FaceSetting{}; }
    // Metering may use the previous location, inspection never does.
    void sample(const cv::Mat& bgr,Json& q) const;
    // Return true while the current frame must be excluded from Cycle.
    bool observe(const Json& quality,FaceSetting applied,bool settling,bool failed,
                 int64_t ms,double fps);
    void restore(bool giveUp=false);
private:
    FaceSetting setting;
    cv::Point center{};
    double span=0;
    int attempts=0,consecutive=0,missing=0,clear=0,failures=0;
    int64_t started=0,last=0,retryAfter=0;
    bool searching=false,restoring=false,exhausted=false,unavailable=false;
    bool reducing=false;
    std::string spec;
};
}
