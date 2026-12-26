#pragma once
#include "common/types.hpp"

namespace iv {
struct DeskReference;

class Vision {
public:
    explicit Vision(const Json& cfg);
    Observation observe(const cv::Mat& bgr);
    // Only for comparing a new frame with an already locked open bore.
    // Returns geometry, never a frame eligible for defect scoring.
    std::optional<Json> recheckNotch(const cv::Mat& locked,const cv::Mat& current,Json& evidence) const;
    // Presence only. A marginal frame may never start a result or enter scoring.
    bool sameClosedRing(const cv::Mat& locked,const Json& pose,
                        const cv::Mat& current,const Observation& sample) const;
    // 仅供离线配准对照。固定 ROI 中心与零角度，不修改时序状态。
    AlignedPart fixedCrop(const cv::Mat& bgr,cv::Mat& originalBinary) const;
    void reset();
    void setDesk(const DeskReference& desk);
    cv::Point2d rawPoint(cv::Point2d corrected) const;
    cv::Mat project(const AlignedPart& part, const cv::Mat& canvas) const;
    cv::Mat alignMask(const AlignedPart& part, const cv::Mat& original) const;

private:
    struct Analysis;
    Json specs_;
    std::vector<Vision> alternatives_;
    Observation observeOne(const cv::Mat& bgr,const Json* profile);
    std::optional<Observation> observeGuideCut(const cv::Mat& bgr,bool split);
    cv::Mat region(const cv::Mat& bgr) const;
    cv::Mat foreground(const cv::Mat& gray,Json& evidence) const;
    cv::Size size_;
    cv::Rect roi_;
    cv::Mat rectify_, distort_, background_, previous_;
    cv::Mat originalDesk_;
    std::string deskSlot_="factory",deskHash_;
    double deskMean_=0;
    void applyDesk(const DeskReference& desk);
    std::optional<cv::Point2d> previousCenter_;
    Json quality_, reference_, segmentation_;
    Json calibrationId_;
    bool hexagon_=false;
    double scale_=0, pixelsPerMm_=0;
};
} // namespace iv
