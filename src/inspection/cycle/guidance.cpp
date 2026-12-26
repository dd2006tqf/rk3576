#include "inspection/cycle/guidance.hpp"
#include <cmath>
#include <map>

namespace iv {
const char* interruptionText(Interruption reason) {
    switch (reason) {
    case Interruption::None: return "";
    case Interruption::LightLost: return "检测期间照度失效";
    case Interruption::InputChanged: return "到位或照度条件已变化";
    case Interruption::Removed: return "工件提前移走或照度失效";
    case Interruption::PresenceLost: return "新帧未确认单件在位，请清台后重检";
    case Interruption::SignatureChanged: return "检测中规格或缺口变化，请清台后重检";
    case Interruption::ImageChanged: return "成像或轮廓已变化，撤销本件绿灯";
    }
    return "检测条件中断";
}

bool needsImageCheck(const Json& quality) {
    const auto reason = quality.find("reason");
    const bool check = reason != quality.end() &&
        (*reason == "metal_exposure" || *reason == "blur" ||
         *reason == "insufficient_opposite_pairs" || *reason == "hole_offset" || *reason == "position");
    const auto open = quality.find("unresolved_open_outline");
    return check || (open != quality.end() && *open == true);
}

// The prompt may wait for persistent blur. The actual frame never does:
// it still breaks a stable run and cannot be locked as a good observation.
void focusPrompt(Json& q,const Json& previous,const Frame& frame,int maxGap) {
    if(q.value("reason","")!="blur") return;
    const auto gap=frame.mono-previous.value("frame_mono_ms",int64_t{});
    const bool continued=gap>0 && gap<=maxGap && previous.value("session","")==frame.session &&
                         q.value("spec_id","")==previous.value("spec_id","");
    const auto since=continued?previous.value("blur_since_ms",frame.mono):frame.mono;
    q["blur_since_ms"]=since;
    q["checking_focus"]=frame.mono-since<800;
}

std::string observationHint(const Observation& ob) {
    if(ob.quality.contains("through_notch")) {
        if(ob.reason=="insufficient_opposite_pairs") return "疑似缺口，正在复核对边，请放稳";
        if(ob.reason=="hole_offset") return "疑似缺口，孔心偏移，请平放复核";
    }
    if(ob.quality.value("unresolved_open_outline",false))
        return "孔边未辨清，请检查反光或缺口";
    if(ob.reason=="metal_exposure") {
        const auto cause=ob.quality.value("metal_exposure_cause","");
        if(cause=="bright" && ob.quality.contains("saturation_ratio") && ob.quality.at("saturation_ratio").is_number()) {
            const auto percent=std::lround(100*ob.quality.at("saturation_ratio").get<double>());
            return "端面过曝约 "+std::to_string(percent)+"%，请减少直射光";
        }
        if(cause=="bright_patch") return "端面局部反光，请调整光照角度";
        if(cause=="dark" || cause=="dark_patch") return "端面有暗区，请移开遮挡或补光";
    }
    if(ob.reason=="blur" && ob.quality.value("checking_focus",false))
        return "正在确认清晰度，请保持不动";
    if(ob.reason=="blur" && ob.quality.contains("laplacian_variance_min")) {
        const auto block=ob.quality.value("focus_block","");
        if(block=="outer") return "外沿不清，请检查遮挡和焦距";
        if(block=="bore") return "孔边不清，请检查反光和焦距";
        if(block=="visible") return "可见端面不足，请减少反光";
        if(block=="geometry") return "轮廓复核未通过，请平放并对中";
        return "端面细节不足，请放稳并检查焦距";
    }
    if(ob.reason=="unknown_spec" || ob.reason=="spec_ambiguous" || ob.reason=="spec_unverified") {
        std::string text=ob.reason=="unknown_spec"?"规格未匹配":
                         ob.reason=="spec_ambiguous"?"规格匹配不唯一":"规格尚未验证";
        const auto area=ob.quality.find("outer_area_px2");
        if(area!=ob.quality.end() && area->is_number())
            text+="，轮廓 "+std::to_string(std::lround(area->get<double>()))+" px²";
        return text+"，请人工复核";
    }
    if(ob.reason=="frame_exposure" && ob.quality.contains("exposure_side")) {
        const bool dark=ob.quality.at("exposure_side")=="dark";
        const auto& limit=ob.quality.at("frame_mean_range")[dark?0:1];
        // Round away from the boundary so the displayed comparison is always true.
        const double mean=ob.quality.at("frame_mean").get<double>();
        const auto level=std::to_string(static_cast<int>(dark?std::floor(mean):std::ceil(mean)));
        return std::string(ob.quality.contains("guide_frame_mean")?"大件取图区偏":"检测框偏")+
               (dark?"暗 ":"亮 ")+level+(dark?" < ":" > ")+limit.dump()+
               (dark?"，移开遮挡或补光":"，减少直射光");
    }
    static const std::map<std::string,std::string> reasons={
        {"desk_mismatch","底板亮度变化过大，请检查底板选择或重新学习"},
        {"multiple_objects","检测区内有多个物体，请只保留一件"},
        {"uncertain_presence","定位框内有局部变化，请检查遮挡或反光"},
        {"low_contrast_outline","轮廓偏暗，请均匀补光后复核"},
        {"no_part_outline","未找到完整外轮廓，请调整摆放"},
        {"unexpected_outline","轮廓尺寸异常，请检查规格和遮挡"},
        {"no_central_hole","未找到中心孔，请检查摆放和光照"},
        {"multiple_holes","出现多个孔，检查反光或遮挡"},
        {"hole_borderline","孔径接近定位边界，请保持不动"},
        {"frame_exposure","请检查检测框内的亮度"},
        {"metal_exposure","端面存在过亮或过暗区域，请调整光照"},
        {"occlusion","检测区有遮挡，请移开手或工具"},
        {"clipped_part","工件靠近边界，请移至检测区中央"},
        {"position","请将螺母移至检测区中央"},
        {"motion","画面有移动，请松手等待稳定"},
        {"insufficient_opposite_pairs","对边不清，请对准十字并减少反光"},
        {"edge_residual","边缘不清，请检查反光和遮挡"},
        {"inconsistent_edges","六角边方向不清，请平放并移开手"},
        {"missing_flat_edges","六角边不清，请检查反光和遮挡"},
        {"hole_offset","孔与外轮廓偏心，请摆正后复核"},
        {"open_boundary","孔和外缘未分开，请检查反光或缺损"},
        {"hole_not_visible","孔不清楚，请检查遮挡和反光"},
        {"metal_not_visible","端面不清楚，请检查光照和遮挡"},
        {"blur","图像清晰度不足，请检查焦距"},
        {"empty","工件已移开，正在确认空台"}
    };
    auto reason=reasons.find(ob.reason);
    return reason==reasons.end()?"请检查工件位置与成像  "+ob.reason:reason->second;
}
} // namespace iv
