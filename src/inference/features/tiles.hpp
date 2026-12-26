#pragma once
#include "inference/features/features.hpp"

namespace iv::detail {
// 格心与热图一律指向 512 画布。单个网络输入仍只处理一个方形窗口。
struct TileLayout {
    static constexpr int canvas=512;
    int localSide, pitch, grid, size=canvas, stride=canvas;
    std::vector<cv::Rect> windows;
    explicit TileLayout(const Json& bank);
    bool tiled() const {return size!=canvas;}
    Json coordinates() const;
    void bind(Json& binding) const;
};

struct TileCells {
    TileLayout layout;
    std::vector<cv::Point> cells;
    std::vector<int> tileIds;
    std::vector<std::vector<cv::Point>> local;

    TileCells(const TileLayout& layout,const cv::Mat& mask);
    cv::Mat extract(FeatureNet& net,const cv::Mat& bgr,LayerTrace* trace=nullptr) const;
    void render(const std::vector<double>& distances,size_t hot,Scores& result) const;
};
} // namespace iv::detail
