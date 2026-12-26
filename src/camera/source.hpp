#pragma once
#include "camera/exposure/face_exposure.hpp"
#include "common/types.hpp"
#include <functional>
#include <utility>

namespace iv {
class Source {
public:
    virtual ~Source()=default;
    virtual std::optional<Frame> next(int timeoutMs)=0;
    // Only call between next() calls on the camera thread. An empty setting
    // restores the recipe. A failed restoration raises an exception.
    virtual bool setFaceExposure(FaceSetting /*target*/) {return false;}
    void onCapture(std::function<void(const Json&)> listener) {captureListener=std::move(listener);}
protected:
    std::function<void(const Json&)> captureListener;
};
// 专用离线时钟。显式时标优先，否则使用图像随附时间或录像 PTS，绝不回退到相机。
std::unique_ptr<Source> openRecorded(const fs::path& input,std::vector<int64_t> offsets={});
std::unique_ptr<Source> openSource(const Json& config, const fs::path& replay={});
} // namespace iv
