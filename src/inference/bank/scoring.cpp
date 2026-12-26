#include "inference/bank/bank_detail.hpp"
#include <algorithm>
#include <cmath>
#include <limits>

namespace iv::bank_detail {
namespace {
double median(std::vector<double> v) {
    std::sort(v.begin(),v.end());
    return (v[(v.size()-1)/2]+v[v.size()/2])/2;
}
} // namespace

void SpatialBank::prepare() {
    if (rows.empty() || rows.cols != detail::featureWidth || !cv::checkRange(rows) ||
        !index.is_array() || index.size() != size_t(rows.rows))
        throw std::runtime_error("Empty or inconsistent memory bank");
    norms.resize(rows.rows);
    for (int i = 0; i < rows.rows; ++i)
        norms[i] = cv::norm(rows.row(i),cv::NORM_L2SQR);
}

Scores SpatialBank::search(const cv::Mat& features) const {
    const auto& cells=geometry.cells;
    std::vector<double> minimum(cells.size(),std::numeric_limits<double>::infinity());
    std::vector<int> match(cells.size());
    // 分块会让一个位置有多行响应，查询也分批，限制双精度矩阵的峰值占用。
    constexpr int block=512, batch=4096;
    for(int base=0;base<features.rows;base+=batch) {
        cv::Mat q,b,product;
        features.rowRange(base,std::min(features.rows,base+batch)).convertTo(q,CV_64F);
        std::vector<double> qnorm(q.rows);
        for(int i=0;i<q.rows;++i) qnorm[i]=cv::norm(q.row(i),cv::NORM_L2SQR);
        for(int first=0;first<rows.rows;first+=block) {
            const int end=std::min(first+block,rows.rows);
            rows.rowRange(first,end).convertTo(b,CV_64F);
            cv::gemm(q,b,-2.0,cv::noArray(),0.0,product,cv::GEMM_2_T);
            for(int i=0;i<q.rows;++i) {
                const auto* dots=product.ptr<double>(i);
                for(int j=first;j<end;++j) {
                    const double d2=qnorm[i]+norms[j]+dots[j-first];
                    if(d2<minimum[base+i]) {
                        minimum[base+i]=d2;
                        match[base+i]=j;
                    }
                }
            }
        }
    }
    size_t hot=0;
    for(size_t i=0;i<cells.size();++i) {
        if(!std::isfinite(minimum[i])) throw std::runtime_error("Invalid neighbor distance");
        minimum[i]=std::sqrt(std::max(0.0,minimum[i]));
        if(minimum[i]>minimum[hot]) hot=i;
    }
    Scores result;
    result.score=minimum[hot];
    result.evidence={{"hot_grid_xy",{cells[hot].x,cells[hot].y}},{"grid_side",geometry.layout.grid},
                     {"neighbor_row",match[hot]},{"neighbor",index.at(match[hot])}};
    geometry.render(minimum,hot,result);
    result.heatmap.setTo(0,mask==0);
    if(!cv::checkRange(result.heatmap)) throw std::runtime_error("Invalid bank heatmap");
    return result;
}

Json calibrate(const Settings& s,const Json& scores,const Json& counts) {
    const auto total=counts.at("val").at("n_total").get<int>();
    std::vector<double> v;
    for (const auto& entry : scores) {
        double score = entry.at("score").get<double>();
        if (!std::isfinite(score) || score < 0) throw std::runtime_error("Invalid bank score");
        v.push_back(score);
    }
    if (int(v.size()) < s.minVal) throw std::runtime_error("Not enough usable val parts");
    Json result = {{"backend",s.backend},{"method",s.method},{"n_total",total},{"n_valid",v.size()}};
    double threshold;
    if (s.method == "MAD") {
        double center = median(v);
        std::vector<double> dev;
        for (double x : v) dev.push_back(std::abs(x-center));
        double mad = median(dev);
        if (mad == 0) throw std::runtime_error("Zero MAD, cannot freeze bank");
        threshold = center + 3.0*1.4826*mad;
        result["median"] = center;
        result["mad"] = mad;
    } else {
        std::sort(v.begin(),v.end());
        threshold = v[v.size()-v.size()/20-1];
    }
    if (!std::isfinite(threshold)) throw std::runtime_error("Invalid bank threshold");
    result["threshold"] = threshold;
    result["comparison"] = s.comparison();
    result["val_rejected"] = std::count_if(v.begin(),v.end(),[&](double x) {
        return s.rejects(x,threshold);
    });
    return result;
}
} // namespace iv::bank_detail
