#include "vision/recipe.hpp"
#include "common/files.hpp"
#include "neighbor.hpp"
#include "inference/features/tiles.hpp"
#include "vision/vision.hpp"
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>
#include <algorithm>
#include <deque>
#include <fstream>
#include <iterator>

namespace iv {
namespace {
constexpr int side=512;
const cv::Size canvas(side,side);

std::string checkedBytes(const fs::path& file,const Json& expected) {
    std::ifstream in(file,std::ios::binary);
    if(!in) throw std::runtime_error("本机无来源文件或文件不可读 "+file.string());
    std::string bytes((std::istreambuf_iterator<char>(in)),std::istreambuf_iterator<char>());
    if(sha256(bytes)!=expected) throw std::runtime_error("来源文件与建库摘要不符 "+file.string());
    return bytes;
}

cv::Mat decode(const std::string& bytes,int flags) {
    return cv::imdecode(std::vector<uchar>(bytes.begin(),bytes.end()),flags);
}

Json xy(cv::Point p) { return Json::array({p.x,p.y}); }
Json xywh(cv::Rect r) { return Json::array({r.x,r.y,r.width,r.height}); }
cv::Point center(cv::Point cell,int pitch) {
    return {cell.x*pitch+pitch/2,cell.y*pitch+pitch/2};
}

// 上图标出采样中心，下图只放大原像素。局部视窗与网络感受野、缺陷尺寸无关。
Json panel(cv::Mat& out,const cv::Mat& bgr,int x,cv::Point cell,const detail::TileLayout& layout,int tile,
           const std::string& caption,const cv::Scalar& color) {
    const auto p=center(cell,layout.pitch);
    const int y=66, detailTop=y+side+46;
    const cv::Rect crop(std::clamp(p.x-64,0,side-128),std::clamp(p.y-32,0,side-64),128,64);
    auto text=[&](int top,const std::string& value,double scale,cv::Scalar ink) {
        cv::putText(out,value,{x,top},cv::FONT_HERSHEY_SIMPLEX,scale,ink,1,cv::LINE_AA);
    };
    const cv::Scalar muted(200,183,161);
    text(25,caption,0.64,color);
    auto location="GRID  "+xy(cell).dump()+"     ALIGNED  "+xy(p).dump()+" px";
    if(layout.tiled()) location+="     TILE #"+std::to_string(tile);
    text(51,location,0.5,muted);
    cv::Mat overview=out(cv::Rect(x,y,side,side));
    bgr.copyTo(overview);
    if(layout.tiled()) cv::rectangle(overview,layout.windows.at(tile),color,1,cv::LINE_AA);
    cv::circle(overview,p,10,cv::Scalar(15,15,15),4,cv::LINE_AA);
    cv::circle(overview,p,10,color,2,cv::LINE_AA);
    cv::drawMarker(overview,p,color,cv::MARKER_CROSS,7,1,cv::LINE_AA);

    text(y+side+26,"DETAIL     4x     /     128 x 64 px",0.48,muted);
    cv::Mat zoom=out(cv::Rect(x,detailTop,side,256));
    cv::resize(bgr(crop),zoom,zoom.size(),0,0,cv::INTER_NEAREST);
    // 在边栏标记放大后的格心，避免标记覆盖细小纹理。
    int u=x+(p.x-crop.x)*4+2,v=detailTop+(p.y-crop.y)*4+2;
    cv::line(out,{u,detailTop-9},{u,detailTop-2},color,2);
    cv::line(out,{x-9,v},{x-2,v},color,2);
    Json view={{"grid_xy",xy(cell)},{"aligned_px",xy(p)},{"panel_xy",{x,y}},
               {"detail_xywh",xywh(crop)},{"detail_zoom",4}};
    if(layout.tiled()) {
        view["tile"]=tile;
        view["tile_xywh"]=xywh(layout.windows.at(tile));
    }
    return view;
}
} // namespace

struct NeighborImages::Sources {
    std::string packageHash;
    detail::TileLayout layout;
    std::vector<Json> fit;
    std::vector<cv::Point> cells;
    std::vector<int> tileIds;
    std::vector<size_t> rows;
    std::optional<Vision> vision;
    std::deque<std::pair<std::string,AlignedPart>> cache;

    // 25% 抽样库的查询行号和原始行号不同，后者才对应全量库的实物与格心。
    Json entry(size_t fullRow) const {
        const auto& sample=fit.at(fullRow/cells.size());
        auto pos=fullRow%cells.size();
        auto cell=cells[pos];
        Json item={{"source_row",fullRow},{"sample_id",sample.at("sample_id")},
                   {"part_id",sample.at("part_id")},{"x",cell.x},{"y",cell.y}};
        if(layout.tiled()) item["tile"]=tileIds[pos];
        return item;
    }

    Sources(const Json& cfg,const std::string& digest):packageHash(digest),layout(cfg.at("bank")) {
        const fs::path dir=cfg.at("model_dir").get<std::string>();
        auto manifest=Json::parse(checkedBytes(dir/"manifest.json",digest));
        const auto& binding=manifest.at("binding");
        Json expected=Json::object();
        layout.bind(expected);
        if(binding.at("grid")!=layout.grid || binding.contains("tiling")!=layout.tiled() ||
           (layout.tiled() && binding.at("tiling")!=expected.at("tiling")) ||
           binding.at("input_px")!=cfg.at("bank").value("input_px",256) || binding.at("vision")!=visionBinding(cfg))
            throw std::runtime_error("来源库网格或配准参数不匹配");
        auto bytes=[&](const char* file){return checkedBytes(dir/file,manifest.at("sha256").at(file));};
        auto mask=decode(bytes("mask.png"),cv::IMREAD_UNCHANGED);
        detail::TileCells geometry(layout,mask);
        cells=std::move(geometry.cells);
        tileIds=std::move(geometry.tileIds);
        auto samples=Json::parse(bytes("samples.json"));
        for(auto& sample:samples.at("samples"))
            if(sample.at("split")=="fit"&&sample.at("accepted")==true) fit.push_back(std::move(sample));
        if(fit.empty()) throw std::runtime_error("无可追溯的 fit 主图");
        auto index=Json::parse(bytes("index.json"));
        if(!index.is_array()||index.size()!=manifest.at("rows").get<size_t>())
            throw std::runtime_error("建库索引行数不符");
        rows.reserve(index.size());
        for(const auto& item:index) {
            size_t fullRow=item.at("source_row").get<size_t>();
            if(item!=entry(fullRow)) throw std::runtime_error("索引来源、原始行号或格心不匹配");
            rows.push_back(fullRow);
        }
    }

    const AlignedPart& load(const Json& cfg,const Json& sample) {
        const auto& hash=sample.at("sha256").get_ref<const std::string&>();
        auto bytes=checkedBytes(sample.at("image").get<std::string>(),hash);
        for(const auto& item:cache) if(item.first==hash) return item.second;
        if(!vision) vision.emplace(cfg);
        vision->reset();
        auto ob=vision->observe(decode(bytes,cv::IMREAD_COLOR|cv::IMREAD_IGNORE_ORIENTATION));
        if(!ob.part) throw std::runtime_error("来源良品重新配准失败 "+ob.reason);
        if(cache.size()==4) cache.pop_front();
        cache.emplace_back(hash,std::move(*ob.part));
        return cache.back().second;
    }
};

NeighborImages::NeighborImages(const Json& cfg):config(cfg) {}
NeighborImages::~NeighborImages()=default;

Json NeighborImages::save(const fs::path& dir,const cv::Mat& aligned,const Json& e) {
    try {
        if(aligned.size()!=canvas||aligned.type()!=CV_8UC3)
            throw std::runtime_error("当前件缺少 512 × 512 标准图");
        const auto& hash=e.at("package_hash").get_ref<const std::string&>();
        if(!sources) sources=std::make_unique<Sources>(config,hash);
        auto& s=*sources;
        if(s.packageHash!=hash||e.at("grid_side")!=s.layout.grid) throw std::runtime_error("查询包或网格不一致");
        const size_t row=e.at("neighbor_row").get<size_t>();
        size_t fullRow=s.rows.at(row);
        if(e.at("neighbor")!=s.entry(fullRow)) throw std::runtime_error("查询返回的近邻与冻结索引不符");
        auto& hot=e.at("hot_grid_xy");
        cv::Point cell(hot.at(0).get<int>(),hot.at(1).get<int>());
        int hotTile=0;
        if(s.layout.tiled()) {
            const auto& tile=e.at("hot_tile");
            if(e.at("tiles")!=s.layout.coordinates() || !tile.is_number_integer() ||
               tile<0 || tile>=s.layout.windows.size())
                throw std::runtime_error("查询分块或热点块号与来源库不符");
            hotTile=tile.get<int>();
            const auto& peaks=e.at("tile_peaks");
            if(!peaks.is_array() || peaks.size()!=s.layout.windows.size() || !peaks.at(hotTile).is_number() ||
               (e.contains("score") && e.at("score")!=peaks.at(hotTile)))
                throw std::runtime_error("热点块峰值与查询分数不一致");
        }
        // 重叠区的全局格心不唯一，必须同时命中查询返回的块号。
        size_t pos=0;
        while(pos<s.cells.size() && (s.cells[pos]!=cell || s.tileIds[pos]!=hotTile)) ++pos;
        if(xy(cell)!=hot || pos==s.cells.size()) throw std::runtime_error("查询热点不在该块有效网格中");
        if(e.contains("hot_location")&&e.at("hot_location").at("aligned_px")!=xy(center(cell,s.layout.pitch)))
            throw std::runtime_error("热点坐标与采样格心不一致");

        const auto& sample=s.fit.at(fullRow/s.cells.size());
        const auto& good=s.load(config,sample);
        auto sourcePos=fullRow%s.cells.size();
        auto matched=s.cells[sourcePos];
        cv::Mat board(896,1072,CV_8UC3,cv::Scalar(30,21,13));
        auto query=panel(board,aligned,16,cell,s.layout,hotTile,"QUERY   /   HOT CELL",{92,181,255});
        auto source=panel(board,good.bgr,544,matched,s.layout,s.tileIds[sourcePos],
                          "FIT   /   NEAREST   #"+std::to_string(row),{193,222,77});
        if(e.contains("hot_location")) query.update(e.at("hot_location"));
        if(e.contains("score")) query["distance_l2"]=e.at("score");
        source["sample"]=sample;
        auto p=center(matched,s.layout.pitch);
        cv::Mat homogeneous=(cv::Mat_<double>(3,1)<<double(p.x),double(p.y),1.);
        cv::Mat point=good.Ai*homogeneous;
        cv::Point2d corrected(point.at<double>(0),point.at<double>(1));
        auto raw=s.vision->rawPoint(corrected);
        source["corrected_px"]={corrected.x,corrected.y};
        source["raw_px"]={raw.x,raw.y};
        Json result={{"available",true},{"package_hash",hash},{"grid_side",s.layout.grid},
                     {"neighbor_row",row},{"source_row",fullRow},{"query",std::move(query)},
                     {"source",std::move(source)},{"image","neighbor.png"}};
        if(s.layout.tiled()) result["tiles"]=e.at("tiles");
        writePng(dir/"neighbor.png",board);
        result["sha256"]["neighbor.png"]=fileHash(dir/"neighbor.png");
        auto data=result.dump(2)+"\n";
        writeAtomic(dir/"neighbor.json",data);
        result["sha256"]["neighbor.json"]=sha256(data);
        return result;
    } catch(const std::exception& ex) {
        return {{"available",false},{"reason",ex.what()}};
    }
}
} // namespace iv
