#include "vision/recipe.hpp"
#include "common/config.hpp"

namespace iv {
Json visionBinding(const Json& cfg) {
    Json bind;
    for (auto key: {"recipe_id","version","camera","roi_xywh","alignment",
                    "calibration_sha256","background_sha256"})
        bind[key]=cfg.at(key);
    if(cfg.at("alignment").value("contour_model","")=="hexagon-v2") bind["contour_revision"]=2;
    if(bench(cfg)) bind["coordinate_space"]="raw_pixels";
    bind["quality"]=cfg.at("gate").at("quality");
    if(cfg.contains("texture_study")) bind["texture_study"]=cfg.at("texture_study");
    return bind;
}

Json specRecipe(const Json& cfg,const Json& spec) {
    if(!bench(cfg)) throw std::invalid_argument("仅像素试运行允许选择规格");
    Json out=cfg;
    out.erase("bench_specs");
    out["version"]="PIXEL-1"; // Binding revision of each standalone rules package.
    const auto id=spec.at("id").get<std::string>();
    if(id.empty() || id.size()>24 || id.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_")!=std::string::npos)
        throw std::invalid_argument("无效规格编号");
    if(id!="small") {
        out["rules_dir"]=cfg.at("rules_dir").get<std::string>()+"-"+id;
        out["alignment"]["reference"]=spec.at("reference");
        out["rules"]["edge_guard_px"]=spec.at("edge_guard_px");
        if(spec.contains("notch_gray")) out["rules"]["notch_gray"]=spec.at("notch_gray");
        if(spec.contains("chip_jitter_px")) out["rules"]["chip_jitter_px"]=spec.at("chip_jitter_px");
        out["gate"]["quality"]["clipped_area_max_px2"]=spec.at("clipped_area_max_px2");
        auto pad=spec.at("padding_px").get<int>();
        if(pad<0 || pad>64) throw std::invalid_argument("规格取图余量无效");
        const auto& r=cfg.at("roi_xywh");
        out["roi_xywh"]={r.at(0).get<int>()-pad,r.at(1).get<int>()-pad,
                         r.at(2).get<int>()+2*pad,r.at(3).get<int>()+2*pad};
    }
    const auto digest=spec.at("rules_sha256").get<std::string>();
    if(digest.size()!=64 || digest.find_first_not_of("0123456789abcdef")!=std::string::npos)
        throw std::invalid_argument("多规格规则包摘要无效");
    out["rules_sha256"]=digest;
    return out;
}
} // namespace iv
