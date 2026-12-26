#pragma once
#include "vision/vision.hpp"
#include <map>

namespace iv {
class Bank;
class Rules;
struct PartSignature;
struct BackendFailure : std::runtime_error { using std::runtime_error::runtime_error; };
class Engine {
    Vision vision_;
    std::unique_ptr<Rules> rules_;
    std::map<std::string,std::unique_ptr<Rules>> specRules_;
    std::unique_ptr<Bank> bank_,quarter_,farthest_;
    std::string hash_;
    std::map<std::string,std::string> packages_;
public:
    explicit Engine(const Json& cfg,const fs::path& quarterDir={},const fs::path& farthestDir={});
    ~Engine();
    Engine(Engine&&);
    Engine& operator=(Engine&&);
    const std::string& hash() const { return hash_; }
    void reset() { vision_.reset(); }
    void setDesk(const DeskReference& desk) { vision_.setDesk(desk); }
    Observation observe(const cv::Mat& image) { return vision_.observe(image); }
    bool sameClosedRing(const cv::Mat& locked,const Json& pose,
                        const cv::Mat& current,const Observation& sample) const {
        return vision_.sameClosedRing(locked,pose,current,sample);
    }
    bool confirmLockedNotch(const cv::Mat& locked,const cv::Mat& current,const Observation& failed,
                            const PartSignature& signature,Json& evidence) const;
    Json previewQuality(const cv::Mat& image) const {
        // Only read the immutable calibration and background. A paused frame
        // must never seed the motion or stability history of an inspection.
        auto preview=vision_;
        preview.reset();
        return preview.observe(image).quality;
    }
    Result inspect(const cv::Mat& image,const Observation& observation);
    void confirmRim(Result& result,const std::vector<AlignedPart>& previous);
    const std::map<std::string,std::string>& candidatePackages() const;
    std::map<std::string,Result> inspectCandidates(const cv::Mat& image,const Observation& observation);
};
}
