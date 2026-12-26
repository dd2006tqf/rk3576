#include "ui/history/evidence.hpp"
#include "ui/format.hpp"
#include <QStringList>

namespace iv {
namespace {
QString locationText(const Json& position) {
    auto& xy=field(position,"raw_px");
    if(!xy.is_array() || xy.size()!=2 || !xy[0].is_number() || !xy[1].is_number()) return "原图位置缺失";
    return QString("原图 (%1, %2) px").arg(xy[0].get<double>(),0,'f',1).arg(xy[1].get<double>(),0,'f',1);
}

QString measurement(const Json& item,const char* metric,const char* pixels,bool area=false) {
    if(field(item,metric).is_number())
        return QString::number(item.at(metric).get<double>(),'f',3)+(area?" mm²":" mm");
    if(field(item,pixels).is_number()) return val(item,pixels)+(area?" px²":" px");
    return "—";
}
} // namespace

QString decisionText(const Json& evidence) {
    QStringList lines;
    if(field(evidence,"fallback").is_object()) lines<<backendInfo(evidence.at("fallback"));
    if(field(evidence,"backend_failure").is_string()) lines<<val(evidence,"backend_failure");
    auto& q=field(evidence,"quality");
    if(q.is_object()) {
        auto spec=specSummary(q);
        if(!spec.isEmpty()) {
            lines<<"规格匹配    "+spec;
            if(q.contains("recovery_threshold"))
                lines<<"仅复核    固定阈值 "+val(q,"segmentation_threshold")+"    恢复阈值 "+val(q,"recovery_threshold");
            const auto& limits=field(q,"spec_area_range_px2");
            if(limits.is_array() && limits.size()==2 && limits[0].is_number() && limits[1].is_number())
                lines<<QString("模板外轮廓面积范围    %1～%2 px²").arg(limits[0].get<double>()).arg(limits[1].get<double>());
            auto why=specReason(val(q,"reason",""),q);
            if(!why.isEmpty()) lines<<why;
        }
        lines<<"成像与定位";
        lines<<"清晰度 "+val(q,"laplacian_variance")+"    过曝比例 "+val(q,"saturation_ratio")+
               "    暗像素比例 "+val(q,"dark_ratio");
        if(q.contains("inner_bore_checks")) lines<<"孔边反光，已用两级灰度复核内孔中心";
        if(field(q,"quality_tolerance")=="notch_edges") lines<<"已复核缺口两侧边缘，灰度差 "+val(q,"notch_edge_contrast");
        if(field(q,"quality_tolerance")=="visible_focus") lines<<"按可见端面复核清晰度";
        if(field(q,"quality_tolerance")=="ring_edges" || field(q,"quality_tolerance")=="smooth_ring")
            lines<<"已核对端面纹理与边缘，外沿梯度 "+val(q,"outer_edge_gradient")+"，孔缘梯度 "+val(q,"bore_edge_gradient");
        if(q.contains("outer_edge_gradient_ratio") && q.contains("bore_edge_gradient_ratio"))
            lines<<"原图与平滑图的梯度比    外沿 "+val(q,"outer_edge_gradient_ratio")+
                   "    孔缘 "+val(q,"bore_edge_gradient_ratio");
        if(field(q,"quality_tolerance")=="single_bright_patch") lines<<"单处亮斑，已核对端面清晰度";
        lines<<"旋转角 "+val(q,"theta_deg")+"°    拟合残差 "+val(q,"edge_residual_px")+
               " px    标准图比例 "+val(q,"px_per_mm_aligned")+" px/mm";
    }
    const auto& rules=field(evidence,"rules");
    if(rules.is_object()) {
        if(field(field(rules,"chip"),"method")=="through_notch") {
            lines<<""<<"孔缘与外缘连通。未进行划痕和磕碰评分。";
        } else {
            lines<<""<<"规则分数    /    判定上限";
            for(const auto& key:{"scratch","dent","chip"}) {
                const auto& item=field(rules,key);
                const QString name=QLatin1String(key)=="scratch"?"划痕":QLatin1String(key)=="dent"?"磕碰":"缺口";
                lines<<name+"    "+val(item,"score")+" / "+val(item,"threshold")+"    "+val(item,"unit");
            }
        }
        auto& defects=field(rules,"defects");
        if(defects.is_array()&&!defects.empty()) lines<<""<<"超限区域    /    编号对应缺陷叠图";
        for(const auto& d:defects) {
            auto text=val(d,"id")+"    ";
            if(field(d,"channel")=="chip" && field(d,"side")=="through") {
                text+="贯通缺口    中段开口宽度 "+measurement(d,"chip_opening_mm","opening_width_px")+
                      "    方向 "+val(d,"angle_deg")+"°    张角 "+val(d,"width_deg")+"°";
                text+="\n孔缘 "+locationText({{"raw_px",field(d,"start_px")}})+
                      "    外缘 "+locationText({{"raw_px",field(d,"end_px")}});
            } else if(field(d,"channel")=="chip") {
                text+=field(d,"side")=="inner"?"孔缘缺口":"外缘缺口";
                if(d.contains("opening_width_px")) text+="    超差段开口 "+measurement(d,"chip_opening_mm","opening_width_px");
                text+="    径向深度 "+measurement(d,"chip_depth_mm","depth_px")+
                      "    缺失投影面积 "+measurement(d,"chip_area_mm2","area_px2",true)+
                      "    "+locationText(field(d,"peak_edge"));
            } else {
                if(field(d,"channel")=="scratch") text+="划痕跨度 "+measurement(d,"span_mm","span_px");
                else text+="磕碰投影面积 "+measurement(d,"visible_area_mm2","pixel_count",true);
                text+="    "+locationText(field(d,"box_center"));
            }
            lines<<text;
        }
    }
    auto& bank=field(evidence,"bank");
    if(bank.is_object()) {
        lines<<""<<"特征检索    /    "+val(bank,"backend");
        lines<<"最大距离 "+val(bank,"score")+"    超限条件 "+val(bank,"comparison")+" "+val(bank,"threshold");
        lines<<"采样中心    "+locationText(field(bank,"hot_location"))+"    最近良品 "+val(field(bank,"neighbor"),"part_id");
        const auto& tiles=field(bank,"tiles");
        auto block=[&](const Json& number) {
            if(!tiles.is_array() || !number.is_number_integer() || number<0 || number>=tiles.size()) return QString("—");
            return str(tiles.at(number.get<size_t>()).dump());
        };
        if(tiles.is_array()) {
            lines<<"分块取最大响应    标准图 [左,上,宽,高] px";
            lines<<"热点块 "+block(field(bank,"hot_tile"))+"    最近良品块 "+block(field(field(bank,"neighbor"),"tile"));
        }
        lines<<"B 标记表示超限的特征采样位置，无法据此推算缺陷尺寸。";
    }
    return lines.join("\n");
}

QString cycleText(const Json& cycle) {
    if(cycle.empty()) return "本记录无周期数据";
    auto interval=[&](const char* from,const char* to)->QString {
        auto& a=field(cycle,from);
        auto& b=field(cycle,to);
        if(!a.is_number_integer() || !b.is_number_integer()) return "—";
        return QString::number((b.get<qint64>()-a.get<qint64>())/1000.,'f',3)+" ms";
    };
    auto valid=field(cycle,"output_valid");
    return QString("接件周期 %1    ·    曾取得输出资格 %2\n"
                   "到位 → 锁帧    %3\n锁帧 → 提交    %4\n提交 → 继电器回读    %5\n提交 → 界面首次绘制    %6\n"
                   "继电器回读只反映控制板反馈。未记录的时刻显示为 —。\n\n")
        .arg(val(cycle,"cycle"),valid.is_null()?"—":valid==1?"是":"否",
             interval("di_us","lock_us"),interval("lock_us","commit_us"),
             interval("commit_us","ro_readback_us"),interval("commit_us","ui_us"))+jsonText(cycle);
}
} // namespace iv
