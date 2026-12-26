#pragma once
#include "common/types.hpp"
#include <linux/videodev2.h>

namespace iv {
// 一次 STREAMON 对应一组导出句柄。所有读者在 V4L2 归还缓冲前同步完成。
class RgaYuyv {
    struct Impl;
    std::unique_ptr<Impl> impl;
public:
    RgaYuyv(int camera,const v4l2_pix_format& fmt,const std::vector<size_t>& lengths,Json& report);
    ~RgaYuyv();
    cv::Mat convert(unsigned index,const cv::Mat& view,cv::Mat* pairedCpu);
};
}
