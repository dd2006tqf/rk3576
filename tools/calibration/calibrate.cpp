#include "common/files.hpp"
#include "jobs.hpp"
#include <opencv2/calib3d.hpp>
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>
#include <algorithm>
#include <cmath>
#include <iostream>
#include <numeric>
#include <set>

namespace {
using namespace iv;

double positive(const std::string& s) {
    size_t end=0;
    double x=std::stod(s,&end);
    if (end!=s.size() || !std::isfinite(x) || x<=0)
        throw std::runtime_error("Expected a positive number");
    return x;
}

int corners(const std::string& s) {
    double x=positive(s);
    if (x<3 || x>1000 || x!=std::floor(x))
        throw std::runtime_error("Expected a whole number of inner corners per side");
    return static_cast<int>(x);
}

struct Segment {double pixels,mm;};
Segment segment(const Json& c,const Json& endpoints,const std::string& axis={}) {
    auto p=endpoints.get<std::vector<double>>();
    if(p.size()!=5 || !(p[4]>0 && std::isfinite(p[4])))
        throw std::runtime_error("Each scale segment requires [x1,y1,x2,y2,length_mm]");
    for(int i=0;i<4;++i) {
        int limit=c.at(i%2 ? "height" : "width").get<int>();
        if(!(p[i]>=0 && p[i]<limit)) throw std::runtime_error("Scale endpoint outside corrected image");
    }
    double dx=std::abs(p[0]-p[2]),dy=std::abs(p[1]-p[3]);
    if((axis=="x" && dx<=dy) || (axis=="y" && dy<=dx))
        throw std::runtime_error("标尺刻线跨度方向与登记的横纵方向不符");
    return {std::hypot(dx,dy),p[4]};
}

void addScale(Json& c, const fs::path& file) {
    auto table=readJson(file);
    if (!table.is_array() || table.size()!=5)
        throw std::runtime_error("Provide center and four corner ruler measurements");
    std::set<std::string> places;
    std::vector<double> scales;
    for (auto& row:table) {
        auto place=row.at("position").get<std::string>();
        if (place.empty() || !places.insert(place).second)
            throw std::runtime_error("Scale positions must be distinct");
        for (auto axis: {"x","y"}) {
            auto line=segment(c,row.at(axis));
            double scale=line.pixels/line.mm;
            if (!(scale>0 && std::isfinite(scale))) throw std::runtime_error("Invalid scale segment");
            row[std::string(axis)+"_px_per_mm"]=scale;
            scales.push_back(scale);
        }
    }
    std::sort(scales.begin(),scales.end());
    double center=(scales[4]+scales[5])/2;
    c["px_per_mm"]=center;
    c["scale_spread_ratio"]=(scales.back()-scales.front())/center;
    c["scale_table"]=std::move(table);
}

// 独立刻度只用于统计误差。固定原标定的全局比例，不按复测值或位置重新拟合。
Json rulerStudy(const fs::path& base,const fs::path& readings) {
    auto frozen=jobs::bytes(base),input=jobs::bytes(readings);
    const auto c=Json::parse(frozen),study=Json::parse(input);
    const auto digest=sha256(frozen);
    const auto scale=c.at("px_per_mm").get<double>();
    const auto& positions=study.at("positions");
    if(study.at("calibration_sha256")!=digest || !(scale>0 && std::isfinite(scale)) ||
       !positions.is_array() || positions.size()!=5 || !c.at("scale_table").is_array() || c.at("scale_table").size()!=5)
        throw std::runtime_error("需要与冻结标定摘要匹配的五位置读数及原始比例表");
    const auto accuracy=study.value("ruler_accuracy_mm",Json(nullptr));
    if(!accuracy.is_null() && (!accuracy.is_number() || accuracy<=0))
        throw std::runtime_error("标尺精度未知时留空，已知时填写正数");
    std::set<std::string> places;
    std::set<double> originalLengths;
    for(const auto& row:c.at("scale_table")) {
        places.insert(row.at("position").get<std::string>());
        for(auto axis:{"x","y"}) originalLengths.insert(segment(c,row.at(axis)).mm);
    }
    Json groups=Json::array();
    for(const auto& row:positions) {
        auto place=row.at("position").get<std::string>();
        if(place.empty() || !places.erase(place)) throw std::runtime_error("位置重复或不在原标定表中");
        for(auto axis:{"x","y"}) {
            const auto& lines=row.at(axis);
            if(!lines.is_array() || lines.size()!=3)
                throw std::runtime_error("每个位置的横纵方向各需三次独立刻度读数");
            double sum=0,maxAbs=0,lo=0,hi=0,reference=0;
            Json values=Json::array();
            for(const auto& endpoints:lines) {
                auto line=segment(c,endpoints,axis);
                if(originalLengths.count(line.mm) || (reference && reference!=line.mm))
                    throw std::runtime_error("每组三次须使用相同的独立已知长度，不能沿用求比例的刻度长度");
                reference=line.mm;
                double measured=line.pixels/scale,error=measured-reference;
                if(!(measured>0 && std::isfinite(measured)) || !std::isfinite(sum+error))
                    throw std::runtime_error("无效的标尺换算结果");
                if(values.empty()) lo=hi=measured;
                lo=std::min(lo,measured);
                hi=std::max(hi,measured);
                sum+=error;
                maxAbs=std::max(maxAbs,std::abs(error));
                values.push_back({{"segment",endpoints},{"span_px",line.pixels},
                                  {"measured_mm",measured},{"error_mm",error}});
            }
            groups.push_back({{"position",place},{"axis",axis},{"reference_mm",reference},{"readings",values},
                              {"mean_signed_error_mm",sum/3},{"max_abs_error_mm",maxAbs},{"range_mm",hi-lo}});
        }
    }
    return {{"calibration_sha256",digest},{"readings_sha256",sha256(input)},{"px_per_mm",scale},
            {"ruler_accuracy_mm",accuracy},{"scope",accuracy.is_null()?"consistency_only":"reference_comparison"},
            {"groups",groups}};
}

Json solve(const std::vector<std::string>& paths,cv::Size board,double pitch) {
    std::vector<cv::Point3f> grid;
    for (int y=0;y<board.height;++y)
        for (int x=0;x<board.width;++x)
            grid.emplace_back(static_cast<float>(x*pitch),static_cast<float>(y*pitch),0.f);
    std::vector<std::vector<cv::Point2f>> cornersByView;
    Json views=Json::array(),skipped=Json::array();
    cv::Size size;
    for (auto& path:paths) {
        auto gray=cv::imread(path,cv::IMREAD_GRAYSCALE | cv::IMREAD_IGNORE_ORIENTATION);
        if (gray.empty()) throw std::runtime_error("Cannot read "+path);
        if (!size.area()) size=gray.size();
        if (gray.size()!=size) throw std::runtime_error("Mixed camera resolutions");
        std::vector<cv::Point2f> points;
        if (!cv::findChessboardCornersSB(gray,board,points,cv::CALIB_CB_NORMALIZE_IMAGE)) {
            skipped.push_back(path);
            continue;
        }
        cornersByView.push_back(std::move(points));
        views.push_back({{"image",path},{"sha256",fileHash(path)}});
    }
    if (views.size()<3) throw std::runtime_error("Calibrating needs at least three complete chessboard views");
    cv::Mat k,d;
    std::vector<cv::Mat> rotations,translations;
    std::vector<std::vector<cv::Point3f>> objects(views.size(),grid);
    double rms=cv::calibrateCamera(objects,cornersByView,size,k,d,rotations,translations);
    if (!std::isfinite(rms) || !cv::checkRange(k) || !cv::checkRange(d) || d.total()!=5)
        throw std::runtime_error("Camera calibration did not converge");
    for (size_t i=0;i<views.size();++i) {
        std::vector<cv::Point2f> predicted;
        cv::projectPoints(grid,rotations[i],translations[i],k,d,predicted);
        views[i]["rms_px"]=cv::norm(predicted,cornersByView[i],cv::NORM_L2)/std::sqrt(grid.size());
    }
    return {{"width",size.width},{"height",size.height},{"board",{board.width,board.height}},
            {"pitch_mm",pitch},{"K",std::vector<double>(k.begin<double>(),k.end<double>())},
            {"D",std::vector<double>(d.begin<double>(),d.end<double>())},
            {"rms_px",rms},{"views",views},{"skipped",skipped},{"px_per_mm",nullptr}};
}

void correct(const fs::path& file,const std::string& image,const fs::path& out) {
    auto c=readJson(file);
    auto k=c.at("K").get<std::vector<double>>(),d=c.at("D").get<std::vector<double>>();
    auto src=cv::imread(image,cv::IMREAD_COLOR | cv::IMREAD_IGNORE_ORIENTATION);
    if (k.size()!=9 || d.size()!=5 || src.empty() || src.cols!=c.at("width") || src.rows!=c.at("height"))
        throw std::runtime_error("Input does not match the calibration");
    cv::Mat camera(3,3,CV_64F,k.data()),map,aux,dst;
    cv::initUndistortRectifyMap(camera,d,cv::Mat(),camera,src.size(),CV_32FC2,map,aux);
    cv::remap(src,dst,map,aux,cv::INTER_LINEAR);
    if (fs::exists(out)) throw std::runtime_error("Refusing to replace an existing image");
    writePng(out,dst);
}
} // namespace

int main(int argc,char** argv) {
    try {
        if (argc==5 && std::string(argv[1])=="--correct") {
            correct(argv[2],argv[3],argv[4]);
            return 0;
        }
        fs::path out,scale,base,study;
        cv::Size board;
        double pitch=0;
        std::vector<std::string> images;
        for (int i=1;i<argc;++i) {
            std::string arg=argv[i];
            if (arg=="--out" && i+1<argc) out=argv[++i];
            else if (arg=="--scale" && i+1<argc) scale=argv[++i];
            else if (arg=="--base" && i+1<argc) base=argv[++i];
            else if (arg=="--ruler-study" && i+1<argc) study=argv[++i];
            else if (arg=="--board" && i+3<argc) {
                board.width=corners(argv[++i]);
                board.height=corners(argv[++i]);
                pitch=positive(argv[++i]);
            } else if (arg.rfind("--",0)==0) throw std::runtime_error("Invalid option "+arg);
            else images.push_back(arg);
        }
        if(!study.empty()) {
            if(out.empty() || base.empty() || !scale.empty() || board.area() || !images.empty() ||
               fs::exists(fs::symlink_status(out)))
                throw std::runtime_error("独立刻度统计仅接受 --base、--ruler-study 和新的 --out 报告路径");
            auto report=rulerStudy(base,study);
            writeAtomic(out,report.dump(2)+"\n");
            std::cout<<report.dump(2)<<'\n';
            return 0;
        }
        if (out.empty() || (base.empty() ? (!board.area() || images.empty()) :
            (scale.empty() || !images.empty() || board.area()))) {
            std::cerr<<"iv_calibrate --out calib.json --board cols rows pitch_mm [--scale table.json] image...\n"
                     <<"iv_calibrate --correct calib.json image output.png\n"
                     <<"iv_calibrate --base calib.json --scale table.json --out scaled.json\n"
                     <<"iv_calibrate --base scaled.json --ruler-study readings.json --out report.json\n"
                     <<"读数 JSON 含 calibration_sha256、可选 ruler_accuracy_mm 及 positions 数组。\n"
                     <<"五个 position 沿用原标定表，x、y 各填三组校正坐标 [x1,y1,x2,y2,length_mm]。\n";
            return 2;
        }
        if (fs::exists(out)) throw std::runtime_error("Choose a new calibration file");
        auto c=base.empty() ? solve(images,board,pitch) : readJson(base);
        if (!scale.empty()) addScale(c,scale);
        writeAtomic(out,c.dump(2)+"\n");
        std::cout<<Json{{"calibration_file",out.string()},{"calibration_sha256",fileHash(out)},
                        {"width",c.at("width")},{"height",c.at("height")},
                        {"px_per_mm",c.at("px_per_mm")},{"rms_px",c.at("rms_px")}}.dump(2)<<'\n';
        return 0;
    } catch (const std::exception& e) {
        std::cerr<<e.what()<<'\n';
        return 1;
    }
}
