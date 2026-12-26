#include "camera/preview/preview.hpp"
#include "camera/calibration/maps.hpp"
#include "common/files.hpp"
#include <opencv2/imgproc.hpp>

namespace iv {
cv::Mat correctedPreview(const cv::Mat& bgr,const Json& area) {
    if(bgr.empty() || bgr.type()!=CV_8UC3) throw std::invalid_argument("需要有效的相机原图");
    if(area.at("calibration_file").is_null() && area.at("calibration_sha256").is_null()) return bgr;
    auto file=area.at("calibration_file").get<std::string>();
    if(fileHash(file)!=area.at("calibration_sha256"))
        throw std::invalid_argument("草稿的标定文件与摘要不匹配，无法框选校正检测区");
    cv::Mat map,corrected;
    cameraMaps(readJson(file),bgr.size(),map);
    cv::remap(bgr,corrected,map,cv::Mat(),cv::INTER_LINEAR);
    return corrected;
}

std::optional<double> previewGrayMean(const cv::Mat& bgr, const Json& roi) {
    if (bgr.type() != CV_8UC3 || !roi.is_array() || roi.size() != 4) return std::nullopt;
    const cv::Rect area(roi[0].get<int>(), roi[1].get<int>(), roi[2].get<int>(), roi[3].get<int>());
    if (area.empty() || (area & cv::Rect({}, bgr.size())) != area) return std::nullopt;
    cv::Mat gray;
    cv::cvtColor(bgr(area), gray, cv::COLOR_BGR2GRAY);
    return cv::mean(gray)[0];
}
}
