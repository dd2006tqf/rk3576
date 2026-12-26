#include "common/files.hpp"
#include "inference/features/tiles.hpp"
#include <opencv2/imgproc.hpp>
#include <algorithm>

namespace iv::detail {
TileLayout::TileLayout(const Json& bank) {
    const int input=bank.value("input_px",256);
    if(input!=256 && input!=512) throw std::invalid_argument("特征网络输入边长应为 256 或 512");
    localSide=input/8;
    if(bank.contains("tiles")) {
        const auto& config=bank.at("tiles");
        if(!config.is_object() || config.size()!=2 || !config.at("size_px").is_number_integer() ||
           !config.at("stride_px").is_number_integer() ||
           (config.at("size_px")!=256 && config.at("size_px")!=128))
            throw std::invalid_argument("bank.tiles 需要 size_px（128 或 256）和 stride_px");
        size=config.at("size_px");
        if(config.at("stride_px")<size/2 || config.at("stride_px")>=size)
            throw std::invalid_argument("分块步长须在半个块宽至小于一个块宽之间");
        stride=config.at("stride_px");
    }
    pitch=size/localSide;
    grid=canvas/pitch;
    if(stride%pitch) throw std::invalid_argument("分块步长必须是网格间距的整数倍");
    // 最后一块贴齐右、下边缘。不能用填零区域训练额外的良品特征。
    std::vector<int> starts;
    for(int pos=0;pos<canvas-size;pos+=stride) starts.push_back(pos);
    starts.push_back(canvas-size);
    for(int y:starts) for(int x:starts) windows.emplace_back(x,y,size,size);
}

Json TileLayout::coordinates() const {
    Json out=Json::array();
    for(auto r:windows) out.push_back({r.x,r.y,r.width,r.height});
    return out;
}

void TileLayout::bind(Json& binding) const {
    binding["grid"]=grid;
    if(tiled()) binding["tiling"]={{"size_px",size},{"stride_px",stride},{"pitch_px",pitch},
        {"tile_grid",localSide},{"xywh",coordinates()},{"fusion","max_after_linear_resize"}};
}

TileCells::TileCells(const TileLayout& plan,const cv::Mat& mask):layout(plan),local(plan.windows.size()) {
    if(mask.type()!=CV_8UC1 || mask.size()!=cv::Size(plan.canvas,plan.canvas) ||
       cv::countNonZero((mask!=0)&(mask!=255))) throw std::invalid_argument("特征区域掩膜无效");
    for(size_t i=0;i<plan.windows.size();++i) {
        const auto& box=plan.windows[i];
        for(int y=0;y<plan.localSide;++y) for(int x=0;x<plan.localSide;++x) {
            const cv::Point cell(box.x/plan.pitch+x,box.y/plan.pitch+y);
            const cv::Point center=cell*plan.pitch+cv::Point(plan.pitch/2,plan.pitch/2);
            if(!mask.at<uchar>(center)) continue;
            local[i].emplace_back(x,y);
            cells.push_back(cell);
            tileIds.push_back(int(i));
        }
    }
    if(cells.empty()) throw std::invalid_argument("没有有效特征格心");
}

cv::Mat TileCells::extract(FeatureNet& net,const cv::Mat& image,LayerTrace* trace) const {
    if(image.size()!=cv::Size(layout.canvas,layout.canvas) || image.type()!=CV_8UC3)
        throw std::invalid_argument("特征提取需要 512×512 标准 BGR 图像");
    if(!layout.tiled()) return net.extract(image,cells,trace);
    cv::Mat output(int(cells.size()),featureWidth,CV_32F);
    int first=0;
    if(trace) *trace=LayerTrace{};
    Json inputs=Json::array();
    for(size_t i=0;i<layout.windows.size();++i) {
        if(local[i].empty()) continue;
        LayerTrace piece;
        const auto features=net.extract(image(layout.windows[i]),local[i],trace?&piece:nullptr);
        features.copyTo(output.rowRange(first,first+features.rows));
        first+=features.rows;
        if(!trace) continue;
        // 逐块推理，原始张量按块顺序沿 N 轴保存，空块无张量。
        if(inputs.empty()) {
            trace->metadata=piece.metadata;
            for(auto key:{"input_ms","run_ms","output_ms","pool_ms"}) trace->metadata[key]=0.;
        }
        inputs.push_back({{"tile",i},{"rgb_sha256",piece.metadata.at("rgb_sha256")}});
        for(auto key:{"input_ms","run_ms","output_ms","pool_ms"})
            trace->metadata[key]=trace->metadata.at(key).get<double>()+piece.metadata.at(key).get<double>();
        for(int k=0;k<2;++k) {
            trace->layers[k].push_back(piece.layers[k]);
            trace->metadata["tensors"][k?"l3":"l2"]["shape_nchw"][0]=inputs.size();
        }
    }
    if(trace) {
        trace->metadata["tiles"]=layout.coordinates();
        trace->metadata["rgb_sha256"]=sha256(inputs.dump());
        trace->metadata["tile_inputs"]=std::move(inputs);
    }
    return output;
}

void TileCells::render(const std::vector<double>& distances,size_t hot,Scores& result) const {
    if(distances.size()!=cells.size()) throw std::invalid_argument("检索结果与分块格心不匹配");
    result.heatmap=cv::Mat::zeros(layout.canvas,layout.canvas,CV_32F);
    Json peaks=Json::array();
    int first=0;
    for(size_t i=0;i<local.size();++i) {
        if(local[i].empty()) {peaks.push_back(nullptr);continue;}
        cv::Mat map=cv::Mat::zeros(layout.localSide,layout.localSide,CV_32F);
        double peak=0;
        for(const auto& p:local[i]) {
            const double score=distances[first++];
            map.at<float>(p)=float(score);
            peak=std::max(peak,score);
        }
        const auto& box=layout.windows[i];
        cv::Mat expanded,region=result.heatmap(box);
        cv::resize(map,expanded,box.size(),0,0,cv::INTER_LINEAR);
        cv::max(expanded,region,region);
        if(layout.tiled()) peaks.push_back(peak);
    }
    if(layout.tiled()) {
        result.evidence["tiles"]=layout.coordinates();
        result.evidence["tile_peaks"]=std::move(peaks);
        result.evidence["hot_tile"]=tileIds.at(hot);
    }
}
} // namespace iv::detail
