#include "ui/format.hpp"
#include "inspection/cycle/guidance.hpp"
#include <QDateTime>
#include <QStringList>

namespace iv {
QString str(const std::string& s) { return QString::fromStdString(s); }

QString jsonText(const Json& j) { return str(j.dump(2,' ',false,Json::error_handler_t::replace)); }

const Json& field(const Json& j,const char* k) {
    static const Json missing;
    auto it=j.find(k);
    return it==j.end()?missing:*it;
}

QString val(const Json& j,const char* k,QString missing) {
    const auto& x=field(j,k);
    if(x.is_null()) return missing;
    if(x.is_string()) return str(x.get_ref<const std::string&>());
    if(x.is_number_float()) return QString::number(x.get<double>(),'g',6);
    return str(x.dump());
}

QString stamp(const Json& j,const char* k) {
    auto& t=field(j,k);
    return t.is_number_integer()?QDateTime::fromMSecsSinceEpoch(t.get<qint64>()).toString("MM-dd HH:mm:ss.zzz"):"—";
}

QString hexMask(const Json& j,const char* k) {
    auto& x=field(j,k);
    return x.is_number_integer()?QString("%1").arg(x.get<int>(),2,16,QChar('0')).toUpper():"—";
}

QString backendText(const Json& b) {
    if(field(b,"pending")==true) return "待确认 CPU 备用包";
    if(field(b,"degraded")==true) return "ORT CPU · 已降级";
    auto value=val(b,"name","");
    if(value=="capture") return "采集";
    if(value=="opencv-cpu") return "OpenCV CPU";
    if(value=="ort") return "ORT CPU";
    return value.isEmpty()?"未就绪":value.toUpper();
}

QString backendInfo(const Json& b) {
    QStringList lines;
    lines<<backendText(b);
    if(field(b,"package").is_string()) lines<<"算法包  "+val(b,"package");
    if(!val(b,"reason","").isEmpty()) lines<<"降级原因  "+val(b,"reason");
    if(field(b,"self_check").is_object()) lines<<"备用包自检  "+val(b.at("self_check"),"result");
    return lines.join("\n");
}

QString specReason(const QString& code,const Json& quality) {
    if(code=="low_contrast_outline") return "轮廓偏暗，需复核。请均匀补光后重测。";
    if(code=="hole_offset") return "孔与外轮廓偏心，请平放并复核";
    if(code=="blur" && !field(quality,"laplacian_variance_min").is_number())
        return "端面细节不足，请检查反光和焦距";
    if(code!="blur" && code!="unknown_spec" && code!="spec_ambiguous" && code!="spec_unverified" && code!="metal_exposure") return {};
    Observation ob;
    ob.reason=code.toStdString();
    if((code=="metal_exposure" || code=="blur") && quality.is_object()) ob.quality=quality;
    return str(observationHint(ob));
}

QString specSummary(const Json& quality) {
    auto label=val(quality,"spec_label","");
    if(label.isEmpty()) return {};
    const auto& area=field(quality,"outer_area_px2");
    const auto& hole=field(quality,"hole_diameter_px");
    if(area.is_number()) label+=QString("    轮廓 %1 px²").arg(area.get<double>(),0,'f',0);
    if(hole.is_number()) label+=QString("    孔径 %1 px").arg(hole.get<double>(),0,'f',1);
    return label;
}

QString backgroundTitle(const QString& id) {
    if(id=="wood") return "木桌";
    if(id=="black") return "黑色哑光";
    if(id=="gray") return "灰色哑光";
    if(id=="factory") return "原木桌";
    return "未加载";
}
} // namespace iv
