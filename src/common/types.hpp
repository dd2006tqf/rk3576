#pragma once
#include <opencv2/core.hpp>
#include <nlohmann/json.hpp>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace iv {
using Json = nlohmann::json;
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;
inline int64_t monoUs() {
    return std::chrono::duration_cast<std::chrono::microseconds>(Clock::now().time_since_epoch()).count();
}
inline int64_t monoMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count();
}
inline int64_t utcMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

struct Frame {
    cv::Mat bgr;
    std::string session;
    uint64_t seq=0;
    int64_t mono=0, utc=0;
    Json metadata=Json::object();
    cv::Mat rgaCandidate; // 仅 rga_pair 留存。工位主图始终取 bgr。
};
struct AlignedPart {
    cv::Mat bgr, mask, A, Ai;
    cv::Size correctedSize;
    Json evidence=Json::object();
};
struct Observation {
    bool empty=false, present=false, single=false, good=false;
    std::string reason;
    Json quality=Json::object();
    std::optional<AlignedPart> part;
};
struct Scores {
    bool reject=false;
    double score=0, threshold=0;
    cv::Mat heatmap; // 标准图坐标下 CV_32FC1
    cv::Mat difference;
    Json evidence=Json::object();
};
enum class State { Boot, WaitClear, WaitPart, Stabilizing, Inspecting, Fault, Paused };
enum class Decision { None, OK, NG, Review, Error };
inline const char* name(Decision d) {
    constexpr const char* labels[]={"PENDING","OK","NG","REVIEW","ERROR"};
    return labels[static_cast<int>(d)];
}
struct Result {
    Decision decision=Decision::None;
    std::string reason;
    std::optional<double> score, threshold;
    Json evidence=Json::object();
    cv::Mat aligned, overlay, heatmap, difference, pose, rulesHeatmap;
};
} // namespace iv
