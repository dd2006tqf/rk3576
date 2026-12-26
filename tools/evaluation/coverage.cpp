#include "common/files.hpp"
#include "coverage.hpp"
#include "vision/recipe.hpp"
#include "inference/bank/provenance.hpp"
#include "inference/features/tiles.hpp"
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>
#include <array>
#include <cmath>
#include <fstream>
#include <iterator>

namespace iv {
namespace {
constexpr int side=512, rays=720;
constexpr double center=255.5, step=2*CV_PI/rays;
const cv::Size canvas(side,side);

std::string bytes(const fs::path& path,const std::string& digest) {
    std::ifstream in(path,std::ios::binary);
    if(!in) throw std::runtime_error("无法打开覆盖区来源文件 "+path.string());
    std::string data((std::istreambuf_iterator<char>(in)),std::istreambuf_iterator<char>());
    if(sha256(data)!=digest) throw std::runtime_error("覆盖区来源文件摘要不匹配 "+path.string());
    return data;
}

std::string packageHash(const fs::path& path,const Json& config,const char* pin) {
    std::string hash;
    if(!(std::ifstream(path)>>hash) || hash.size()!=64 ||
       (config.contains(pin) && !config.at(pin).is_null() && config.at(pin)!=hash))
        throw std::runtime_error("覆盖区来源包版本不匹配 "+path.string());
    return hash;
}

cv::Mat loadImage(const fs::path& path,const Json& hash,bool binary=true) {
    auto data=bytes(path,hash.get<std::string>());
    cv::Mat image=cv::imdecode(std::vector<uchar>(data.begin(),data.end()),cv::IMREAD_UNCHANGED);
    if(image.type()!=CV_8UC1 || image.size()!=canvas ||
       (binary && cv::countNonZero((image!=0)&(image!=255))))
        throw std::runtime_error("覆盖区图像尺寸或像素格式无效 "+path.string());
    return image;
}

std::string pixelHash(const cv::Mat& m) {
    auto contiguous=m.isContinuous()?m:m.clone();
    return sha256(std::string(reinterpret_cast<const char*>(contiguous.data),
                              contiguous.total()*contiguous.elemSize()));
}

struct Areas {
    cv::Mat evaluation=cv::Mat::zeros(canvas,CV_8U);
    cv::Mat contour=cv::Mat::zeros(canvas,CV_8U);
    cv::Mat centers=cv::Mat::zeros(canvas,CV_8U);
    cv::Mat support, common, commonCenters;
    Json edges=Json::array(), cells=Json::array();

    void reference(const Json& rules,double band) {
        const auto ri=rules.at("inner").at("radius").get<std::array<double,rays>>();
        const auto ro=rules.at("outer").at("radius").get<std::array<double,rays>>();
        for(int i=0;i<rays;++i) {
            if(!(ri[i]>0 && ro[i]>ri[i] && ro[i]<255))
                throw std::runtime_error("规则包参考轮廓异常");
            auto sample=[&](double radius) {
                int x=cvRound(center+radius*std::cos(i*step));
                int y=cvRound(center+radius*std::sin(i*step));
                contour.at<uchar>(y,x)=255;
                return Json::array({x,y});
            };
            edges.push_back({{"ray",i},{"inner_xy",sample(ri[i])},{"outer_xy",sample(ro[i])},
                             {"inner_radius_px",ri[i]},{"outer_radius_px",ro[i]}});
        }
        // 与规则纹理区使用相同的最近角度。外缘向外、孔缘向孔内留出径向带宽。
        for(int y=0;y<side;++y) for(int x=0;x<side;++x) {
            double r=std::hypot(x-center,y-center);
            int i=(cvRound(std::atan2(y-center,x-center)/step)+rays)%rays;
            if(r>=ri[i]-band && r<=ro[i]+band) evaluation.at<uchar>(y,x)=255;
        }
        evaluation|=contour;
    }

    void grid(const cv::Mat& texture,const cv::Mat& mask,const detail::TileLayout& layout) {
        const detail::TileCells geometry(layout,mask);
        const int pitch=layout.pitch;
        std::vector<double> interior(geometry.cells.size());
        cv::Mat eligible=evaluation & texture & mask;
        for(size_t i=0;i<geometry.cells.size();++i) {
            const auto cell=geometry.cells[i];
            const cv::Point p=cell*pitch+cv::Point(pitch/2,pitch/2);
            centers.at<uchar>(p)=255;
            bool inside=eligible.at<uchar>(p)!=0;
            interior[i]=inside;
            Json location={{"grid_xy",{cell.x,cell.y}},{"aligned_xy",{p.x,p.y}},{"common",inside}};
            if(layout.tiled()) location["tile"]=geometry.tileIds[i];
            cells.push_back(std::move(location));
        }
        // 与检索热图共用块内插值和重叠处取最大值，避免跨块边界外推。
        auto interpolated=[&](const std::vector<double>& occupied) {
            Scores result;
            geometry.render(occupied,0,result);
            cv::Mat valid;
            cv::compare(result.heatmap,0,valid,cv::CMP_GT);
            return valid;
        };
        support=mask & interpolated(std::vector<double>(geometry.cells.size(),1.));
        common=eligible & interpolated(interior);
        commonCenters=centers & common;
    }
};

void tint(cv::Mat& image,const cv::Mat& mask,cv::Scalar color,double weight) {
    cv::Mat blend;
    cv::addWeighted(image,1-weight,cv::Mat(canvas,CV_8UC3,color),weight,0,blend);
    blend.copyTo(image,mask);
}

cv::Mat overlay(const cv::Mat& gray,const cv::Mat& texture,const Areas& a,bool commonOnly) {
    cv::Mat image;
    cv::cvtColor(gray,image,cv::COLOR_GRAY2BGR);
    image.convertTo(image,-1,0.62);
    if(commonOnly) {
        tint(image,a.common,{147,201,23},0.55);
    } else {
        tint(image,a.evaluation,{50,135,244},0.42);
        tint(image,texture,{237,187,43},0.60);
        image.setTo(cv::Scalar(202,62,255),a.contour);
    }
    const auto& centers=commonOnly?a.commonCenters:a.centers;
    std::vector<cv::Point> points;
    cv::findNonZero(centers,points);
    for(auto p:points) cv::circle(image,p,1,{255,255,255},cv::FILLED);
    return image;
}

void imageFile(const fs::path& out,const std::string& name,const cv::Mat& image,Json& files) {
    const auto path=out/(name+".png");
    writePng(path,image);
    Json entry={{"file",path.filename().string()},{"sha256",fileHash(path)},
                {"pixels_sha256",pixelHash(image)}};
    if(image.type()==CV_8UC1) entry["pixels"]=cv::countNonZero(image);
    files[name]=std::move(entry);
}

void coordinates(const fs::path& out,const std::string& name,const Json& values,Json& files) {
    auto path=out/(name+".json");
    auto data=values.dump()+"\n";
    writeAtomic(path,data);
    files[name]={{"file",path.filename().string()},{"sha256",sha256(data)},{"count",values.size()}};
}
} // namespace

Json saveCoverage(const Json& cfg,const fs::path& out) {
    if(cfg.at("mode")!="fusion") throw std::invalid_argument("覆盖区需要规则与特征联合配方");
    if(out.empty() || (fs::exists(out) && (!fs::is_directory(out) || !fs::is_empty(out))))
        throw std::invalid_argument("请指定新的覆盖区目录");
    const fs::path ruleDir=cfg.at("rules_dir").get<std::string>();
    const fs::path bankDir=cfg.at("model_dir").get<std::string>();
    const auto ruleHash=packageHash(ruleDir/"rules.sha256",cfg,"rules_sha256");
    const auto bankHash=packageHash(bankDir/"manifest.sha256",cfg.at("bank"),"package_sha256");
    const auto rules=Json::parse(bytes(ruleDir/"rules.json",ruleHash));
    const auto manifest=Json::parse(bytes(bankDir/"manifest.json",bankHash));
    const auto samples=Json::parse(bytes(bankDir/"samples.json",
        manifest.at("sha256").at("samples.json").get<std::string>()));
    const auto sources=cohort(rules.at("inputs"),"sample","part");
    if(sources!=cohort(samples.at("samples"),"sample_id","part_id"))
        throw std::runtime_error("配对推理需要相同的 fit/val 实物、样本号和原图，请用同一份清单重新建库");
    const auto& binding=manifest.at("binding");
    const auto network=cfg.at("backend")=="ort"?"features.onnx":"features.rknn";
    const auto& networkDigest=manifest.at("sha256").at(network);
    if(binding.at("keep_percent")!=100 || cfg.at("bank").value("keep_percent",100)!=100 ||
       fileHash(bankDir/network)!=networkDigest)
        throw std::runtime_error("配对覆盖区需要原始全量库及其特征模型");
    const auto imaging=visionBinding(cfg);
    const detail::TileLayout layout(cfg.at("bank"));
    Json expected=Json::object();
    layout.bind(expected);
    if(rules.at("method")!="rules-v1" || manifest.at("schema")!=1 ||
       rules.at("binding")!=imaging || binding.at("vision")!=imaging ||
       rules.at("parameters")!=cfg.at("rules") || binding.at("backend")!=cfg.at("backend") ||
       binding.at("input_px")!=cfg.at("bank").value("input_px",256) ||
       binding.at("edge_band_px")!=cfg.at("bank").value("edge_band_px",8) ||
       binding.at("grid")!=layout.grid || binding.contains("tiling")!=layout.tiled() ||
       (layout.tiled() && binding.at("tiling")!=expected.at("tiling")))
        throw std::runtime_error("覆盖区来源包与配方不匹配");
    const auto gray=loadImage(ruleDir/"template.png",rules.at("template_sha256"),false);
    const auto texture=loadImage(ruleDir/"texture.png",rules.at("texture_sha256"));
    const auto mask=loadImage(bankDir/"mask.png",manifest.at("sha256").at("mask.png"));
    if(pixelHash(texture)!=rules.at("mask_hash")) throw std::runtime_error("规则纹理区像素摘要不匹配");

    const Json options=cfg.value("evaluation",Json::object());
    double band=options.value("edge_band_px",binding.at("edge_band_px").get<double>());
    if(!(band>=0 && band<256)) throw std::invalid_argument("评价区带宽必须处于 [0,256) 像素");
    Areas a;
    a.reference(rules,band);
    a.grid(texture,mask,layout);
    const bool textureOnly=cfg.contains("texture_study");
    if(textureOnly) {
        const auto& study=cfg.at("texture_study");
        if(study.at("pixels_sha256")!=pixelHash(a.common) ||
           study.at("pixels_sha256")!=pixelHash(texture) || study.at("pixels_sha256")!=pixelHash(mask) ||
           study.at("source_samples_sha256")!=sha256(sources.dump()) ||
           study.at("network_sha256")!=networkDigest)
            throw std::runtime_error("纹理对照与冻结的共同区域、原图或模型不符");
        a.contour.setTo(0);
        a.edges.clear();
    }

    Json versions={{"imaging",imaging},{"mode","fusion"},{"rules",ruleHash},{"bank",bankHash}};
    Json summary={
        {"schema",1},{"engine_sha256",sha256(versions.dump())},{"rules_sha256",ruleHash},
        {"bank_sha256",bankHash},{"template_sha256",rules.at("template_sha256")},
        {"source_samples_sha256",sha256(sources.dump())},{"source_count",sources.size()},
        {"scope",textureOnly?"common_texture":"full"},{"network_sha256",networkDigest},
        {"canvas_px",side},{"center_xy",{center,center}},{"ray_step_deg",0.5},
        {"ray_direction","clockwise_from_positive_x"},{"grid_side",layout.grid},{"grid_pitch_px",layout.pitch},
        {"edge_band_px",band},{"band_source",options.contains("edge_band_px")?
                             "evaluation.edge_band_px":"bank.binding.edge_band_px"},
        {"definitions",{
            {"M_eval","fit 良品内外参考半径之间的端面，径向双侧扩展并保留取整后的边界采样点"},
            {"A_texture","冻结的纹理搜索区，实际评分另与每件可见金属取交集"},
            {"A_contour","720 条射线的内外参考边界采样点，逐件实测位置随轮廓变化"},
            {"B_mask","特征包的固定掩膜，用于筛选查询格心和裁剪插值热图"},
            {"B_centers","特征包实际查询格心，按行列顺序记录"},
            {"B_support","B_mask 内可从已选格心获得非零线性插值权重的位置"},
            {"M_common","M_eval、A_texture 和 B_mask 的交集，限于交集内格心的插值覆盖区"},
            {"B_common_centers","M_common 内的查询格心，单独的纹理对照仍需重建库并重新定阈值"}
        }},
        {"common_available",cv::countNonZero(a.commonCenters)>0},
        {"legend",{{"M_eval","orange"},{"A_texture","blue"},{"A_contour","magenta"},
                   {"M_common","green"},{"grid_centers","white"}}}
    };
    if(layout.tiled()) {
        summary["tiling"]=binding.at("tiling");
        summary["definitions"]["B_centers"]="坐标表按块号和块内行列记录全局格心，重叠格心逐块保留，掩膜按像素取并集";
        summary["definitions"]["B_support"]="各块独立线性插值后，在 B_mask 内有任一块权重大于零的位置";
    }
    if(textureOnly) {
        summary["texture_study"]=cfg.at("texture_study");
        auto& definitions=summary["definitions"];
        definitions["A_contour"]="仅比较端面内区纹理，已关闭缺口通道";
        definitions["B_common_centers"]="重建特征库和查询时使用的全部格心";
    }
    auto stage=out.parent_path()/(".coverage-"+uid());
    if(!fs::create_directories(stage)) throw std::runtime_error("无法创建覆盖区暂存目录");
    try {
        auto& masks=summary["masks"];
        imageFile(stage,"M_eval",a.evaluation,masks);
        imageFile(stage,"M_common",a.common,masks);
        imageFile(stage,"A_texture",texture,masks);
        imageFile(stage,"A_contour",a.contour,masks);
        imageFile(stage,"B_mask",mask,masks);
        imageFile(stage,"B_support",a.support,masks);
        imageFile(stage,"B_centers",a.centers,masks);
        imageFile(stage,"B_common_centers",a.commonCenters,masks);
        coordinates(stage,"A_contour",a.edges,summary["coordinates"]);
        coordinates(stage,"B_centers",a.cells,summary["coordinates"]);
        imageFile(stage,"overlay",overlay(gray,texture,a,false),summary["images"]);
        imageFile(stage,"common_overlay",overlay(gray,texture,a,true),summary["images"]);
        auto data=summary.dump(2)+"\n";
        writeAtomic(stage/"coverage.json",data);
        summary["coverage_sha256"]=sha256(data);
        writeAtomic(stage/"coverage.sha256",summary.at("coverage_sha256").get<std::string>()+"\n");
        fs::rename(stage,out);
    } catch(...) {
        std::error_code ignored;
        fs::remove_all(stage,ignored);
        throw;
    }
    return summary;
}
} // namespace iv
