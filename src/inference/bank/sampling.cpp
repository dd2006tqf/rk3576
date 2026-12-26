#include "inference/bank/bank_detail.hpp"
#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>
#include <random>

namespace iv::bank_detail {
namespace {
int firstSourceRow(unsigned seed,int count) {
    std::mt19937 random(seed);
    return int(random()%count);
}
} // namespace

// Sample each part and quadrant without replacement, allocating leftover rows
// in descending order of fractional quota, resolving ties by stratum order.
std::vector<int> SpatialBank::stratified(unsigned seed) const {
    const auto& cells=geometry.cells;
    const int grid=geometry.layout.grid;
    std::vector<std::vector<int>> groups(4*(rows.rows/cells.size()));
    for (int i = 0; i < rows.rows; ++i) {
        auto p = cells[i % cells.size()];
        int quadrant = 2*(p.y >= grid/2) + (p.x >= grid/2);
        groups[4*(i/cells.size())+quadrant].push_back(i);
    }
    std::vector<int> order(groups.size()), selected;
    std::iota(order.begin(),order.end(),0);
    std::stable_sort(order.begin(),order.end(),[&](int a,int b) {
        return groups[a].size()%4 > groups[b].size()%4;
    });
    int extra = rows.rows/4;
    for (auto& group : groups) extra -= int(group.size()/4);
    std::mt19937 random(seed);
    for (int g : order) {
        auto& ids = groups[g];
        int count = int(ids.size()/4) + (extra > 0);
        if (extra > 0) --extra;
        std::shuffle(ids.begin(),ids.end(),random);
        selected.insert(selected.end(),ids.begin(),ids.begin()+count);
    }
    return selected;
}

// 每次只更新到新中心的距离。负值标识已选行，保证重复向量也能无放回抽满。
std::vector<int> SpatialBank::farthest(unsigned seed,Json& trace) const {
    const int budget=rows.rows/4;
    std::vector<int> selected;
    std::vector<double> nearest(rows.rows,std::numeric_limits<double>::infinity()),radii;
    int pick=firstSourceRow(seed,rows.rows);
    for(int step=0;step<budget;++step) {
        selected.push_back(pick);
        nearest[pick]=-1;
        const auto* center=rows.ptr<float>(pick);
        int next=-1;
        for(int i=0;i<rows.rows;++i) {
            if(nearest[i]<0) continue;
            const auto* point=rows.ptr<float>(i);
            double d2=0;
            for(int j=0;j<rows.cols;++j) {
                double delta=double(point[j])-center[j];
                d2+=delta*delta;
            }
            nearest[i]=std::min(nearest[i],d2);
            // 顺序扫描，同距保留较小的原行号。预算最多为总行数的四分之一。
            if(next<0 || nearest[i]>nearest[next]) next=i;
        }
        pick=next;
        radii.push_back(std::sqrt(nearest[next]));
    }
    for(double& distance:nearest) distance=std::sqrt(std::max(0.0,distance));
    trace={{"source_rows",rows.rows},{"first_source_row",selected.front()},
           {"selection_order",selected},{"radius_l2_by_step",radii},
           {"max_coverage_l2",radii.back()},{"coverage_l2_by_source",nearest}};
    return selected;
}

SpatialBank SpatialBank::quarter(const Settings& s,Json& trace) const {
    if(rows.rows<4) throw std::runtime_error("全量库不足四行，25% 抽样预算为空");
    auto selected=s.sampling=="farthest"?farthest(s.seed,trace):stratified(s.seed);
    // 执行顺序另存。库文件仍按原行号排序，保持近邻并列时的顺序和来源索引。
    std::sort(selected.begin(),selected.end());
    SpatialBank result(mask,geometry.layout);
    for(int row:selected) {
        result.rows.push_back(rows.row(row));
        result.index.push_back(index.at(row));
    }
    return result;
}

// 不重新执行贪心搜索。加载时核对预算、首行、轨迹与冻结行的对应关系。
void SpatialBank::checkSelection(const Json& trace,unsigned seed,size_t fitCount) const {
    const int total=trace.at("source_rows").get<int>();
    const auto& distances=trace.at("coverage_l2_by_source");
    const auto& radii=trace.at("radius_l2_by_step");
    auto order=trace.at("selection_order").get<std::vector<int>>();
    if(total/4!=rows.rows || size_t(total)!=fitCount*geometry.cells.size() ||
       !distances.is_array() || distances.size()!=size_t(total) ||
       !radii.is_array() || radii.size()!=index.size() || order.size()!=index.size() ||
       order.front()!=firstSourceRow(seed,total) || trace.at("first_source_row")!=order.front() ||
       trace.at("max_coverage_l2")!=radii.back())
        throw std::runtime_error("最远点采样预算、首行或覆盖轨迹不匹配");
    double last=std::numeric_limits<double>::infinity(),maxDistance=0;
    for(const auto& item:radii) {
        double radius=item.get<double>();
        if(!std::isfinite(radius) || radius<0 || radius>last)
            throw std::runtime_error("最远点覆盖半径无效或出现增大");
        last=radius;
    }
    for(const auto& item:distances) {
        double distance=item.get<double>();
        if(!std::isfinite(distance) || distance<0) throw std::runtime_error("覆盖距离无效");
        maxDistance=std::max(maxDistance,distance);
    }
    if(maxDistance!=last) throw std::runtime_error("最终覆盖半径与覆盖距离不符");
    std::sort(order.begin(),order.end());
    for(size_t i=0;i<order.size();++i) {
        int row=order[i];
        if(row<0 || row>=total || (i && row==order[i-1]) ||
           index.at(i).at("source_row")!=row || distances.at(row)!=0)
            throw std::runtime_error("最远点抽样索引与覆盖记录不匹配");
    }
}
} // namespace iv::bank_detail
