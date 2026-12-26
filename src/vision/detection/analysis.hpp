#pragma once
#include "vision/vision.hpp"

namespace iv::vision_detail {
using Point = cv::Point2d;
using Contour = std::vector<cv::Point>;
constexpr double deg = CV_PI / 180;

inline bool within(double x, const Json& r) {
    return x>=r[0].get<double>() && x<=r[1].get<double>();
}

double median(std::vector<double> v);
int largestBlob(const cv::Mat& mask,int* runnerUp=nullptr);

// A single radial cut connects the bore to the background. RETR_TREE then
// reports just one C-shaped contour. Use the hull for scale and the exterior
// veto only. Keep the original open mask for the NG-only inspection.
struct OpenNotch {
    Contour hull,outerSamples;
    Point bore;
    double diameter;
    bool strongChannel=false,needsEdgeCheck=false;
    Json evidence=Json::object();
};

std::string pose(const Contour& outline, Point hole, const Json& ref, bool hexagon,
                 Point& center, double& theta, Json& evidence, const Json* excludeCut=nullptr);
std::optional<OpenNotch> throughNotch(const cv::Mat& gray,const cv::Mat& binary,
                                     const Contour& body,const Json& profile,
                                     const Json& ref,Point origin,int threshold,Json& quality);
double notchEdgeContrast(const cv::Mat& gray,const Json& cut,Point origin);
bool recheckCutFlats(const cv::Mat& gray,const OpenNotch& cut,const Json& profile,
                     const Json& ref,Point origin,const std::string& why,
                     Point& center,double& theta,Json& ev);
} // namespace iv::vision_detail

namespace iv {
// One frame, one candidate profile. Only the exposure and pose stages
// update the detector's history. All other measurements expire with the frame.
struct Vision::Analysis {
    Analysis(Vision& detector,const Json* spec,Observation& output)
        : vision(detector),profile(spec),ob(output),ev(output.quality),
          origin(detector.roi_.x,detector.roi_.y),learned(detector.deskSlot_!="factory") {}

    // An empty reason advances to the next stage. Keep partial evidence on failure.
    std::string checkExposure(const cv::Mat& bgr);
    std::string checkPresence();
    std::string segment();
    std::string recoverOutline(cv::Mat& clean);
    std::string checkExterior();
    std::string locateBore();
    std::string locatePose();
    std::string checkQuality();
    std::string checkNotchFocus(double focus,double& minFocus);
    void checkVisibleFocus(const cv::Mat& metal,const cv::Mat& lap,int count,
                           double focus,double saturation,bool largeRing,double& minFocus);
    std::string align();

    Vision& vision;
    const Json* profile;
    Observation& ob;
    Json& ev;
    const cv::Point2d origin;
    const bool learned;

    cv::Mat corrected,gray,diff,adjusted;
    double mean=0,motion=0;
    std::optional<cv::Point2d> last;

    cv::Mat binary;
    std::vector<vision_detail::Contour> contours;
    std::vector<cv::Vec4i> hierarchy;
    int body=-1,holeIndex=-1;
    double expected=0,area=0;
    bool wrongArea=false;
    std::optional<vision_detail::OpenNotch> notch;
    std::optional<cv::Point2d> hole;

    cv::Point2d full;
    double theta=0,centerShift=0;
};
} // namespace iv
