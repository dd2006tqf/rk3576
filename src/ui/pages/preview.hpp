#pragma once
#include "inspection/station.hpp"
#include "ui/widgets/picture.hpp"

namespace iv {
// 两个预览页共用青框和显示回执，通用图片控件只负责显示。
inline void showPreview(Picture& image,const View& v,const Json& config,Station& station) {
    if(bench(config)) {
        const auto& r=config.at("roi_xywh");
        image.guide=QRectF(r[0].get<int>(),r[1].get<int>(),r[2].get<int>(),r[3].get<int>());
    }
    if(image.display(v.preview?v.preview->bgr:cv::Mat()) && v.preview)
        station.previewed(*v.preview);
}
} // namespace iv
