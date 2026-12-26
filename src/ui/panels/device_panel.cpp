#include "ui/panels/device_panel.hpp"
#include "common/config.hpp"
#include "inspection/station.hpp"
#include "ui/format.hpp"
#include "ui/widgets/plot.hpp"
#include "ui/widgets/theme.hpp"
#include "ui/widgets/widgets.hpp"
#include <QDateTime>

namespace iv {
DevicePanel::DevicePanel():
    can(label()), ro(label()), light(label()), camInfo(label()), network(label()), alarm(label()),
    backendStatus(label()), illumination(new Plot("lx")), log(viewer()),
    confirm(button("确认恢复")), diagnose(button("导出诊断记录")), refresh(button("刷新事件")) {}

void DevicePanel::updateDevices(const View& v,const Json& config,bool visible,const QString& greenText) {
    const Json& d=v.devices;
    auto& module=field(d,"can");
    auto& rtu=field(d,"light");
    auto& tcp=field(d,"tcp");
    bool site=industrial(config),linked=field(d,"linked")==true,roOk=field(d,"ro_valid")==true;
    bool fresh=field(d,"lux_fresh")==true;
    qint64 now=utcMs();
    auto& p=illumination->points;
    auto& highlights=illumination->secondary;
    if(!p.empty() && now<p.last().x()) {p.clear();highlights.clear();}
    while(!p.empty()&&(p.first().x()<now-60000 || p.size()>=310)) {
        p.removeFirst();
        highlights.removeFirst();
    }
    const auto& limits=field(rtu,"limits_lx");
    illumination->lower=limits.is_array()?limits.at(0).get<double>():-1;
    illumination->upper=limits.is_array()?limits.at(1).get<double>():-1;
    illumination->secondUnit="%";
    const bool raw=bench(config);
    illumination->unit=raw?"原始值":"lx";
    auto& lux=raw?field(rtu,"raw_value"):field(d,"lux");
    p.append(QPointF(now,fresh&&lux.is_number()?lux.get<double>():-1.));
    auto& saturated=field(v.quality,"saturation_ratio");
    const auto& stampMs=field(v.quality,"frame_mono_ms");
    bool current=v.cameraOk && !v.paused && v.preview && stampMs.is_number_integer() &&
        field(v.quality,"session")==v.preview->session &&
        monoMs()-stampMs.get<int64_t>()<config.at("gate").at("camera_timeout_ms").get<int>();
    highlights.append(QPointF(now,current&&saturated.is_number()?100*saturated.get<double>():-1.));
    if(!visible) return;
    illumination->update();
    alarm->setText((v.muted?QString("已消音   "):QString())+str(v.error.empty()?v.hint:v.error));
    alarm->setToolTip(alarm->text());
    confirm->setEnabled(v.state==State::Fault || v.ngNeedsAck || (site&&v.current==Decision::NG&&!v.muted));
    confirm->setText(v.paused && v.ngNeedsAck && v.state!=State::Fault?"确认 NG":
                     !site||v.muted?"确认恢复":"消音 / 确认恢复");
    auto& meta=v.preview?v.preview->metadata:field(config,"camera");
    auto& controls=field(meta,"controls");
    auto ratio=current&&saturated.is_number()?QString::number(100*saturated.get<double>(),'f',2)+"%":"—";
    camInfo->setText((v.cameraOk?QString("在线   "):QString("离线   "))+val(meta,"device")+"   "+val(meta,"format")+
        "\n"+val(meta,"identity")+"\n曝光 "+val(controls,"exposure_absolute")+"    增益 "+val(controls,"gain")+
        "    过曝率 "+ratio+"\n最后一帧  "+(v.preview?QDateTime::fromMSecsSinceEpoch(v.preview->utc).toString("HH:mm:ss.zzz"):"—"));
    auto& capture=field(meta,"capture");
    const auto fallback=val(capture,"fallback_reason","");
    if(!fallback.isEmpty()) camInfo->setText(camInfo->text()+"    已回退 CPU");
    camInfo->setToolTip("请求 "+val(meta,"transfer")+"    实际 "+val(capture,"path")+
        "\n驱动帧率 "+val(meta,"actual_fps")+"    出队帧率 "+val(capture,"dequeue_fps")+
        "    驱动缺帧 "+val(meta,"dropped")+"    坏帧 "+val(meta,"bad")+
        (fallback.isEmpty()?QString():"\n回退原因  "+fallback));
    tint(camInfo,v.cameraOk&&fallback.isEmpty()?"#d9f4ee":amber);
    if(config.contains("replay_input")) {
        camInfo->setText("本地回放   "+val(meta,"offset_ms")+" ms\n过曝率 "+ratio+"\n独立记录库   "+
                         val(field(config,"storage"),"root"));
        camInfo->setToolTip(val(config,"replay_input"));
    }
    can->setText(!site?"未启用":
        (linked?QString("在线  "):QString("离线  ·  历史值  "))+val(module,"interface")+"  "+val(module,"bitrate")+
        " bps   节点 "+val(module,"node")+"\n原始 "+hexMask(module,"raw")+"     去抖 "+hexMask(module,"stable")+
        (linked?QString("     DI1 %1    DI2 %2").arg(field(d,"in_place")==true?"在位":"空闲",field(d,"pressed")==true?"按下":"松开"):"")+
        "\n最后应答  "+stamp(d,"di_sample_ms")+"   /   "+val(d,"di_age_ms")+" ms"+
        "\n超时 "+val(module,"timeouts")+"   "+val(module,"error",""));
    tint(can,!site?dim:linked?"#d9f4ee":red);
    ro->setText(!site?"继电器及实体灯未启用":
        (roOk?QString("已核对"):linked?QString("待核对  ·  输出未知"):QString("输出未知"))+
        "     "+greenText+"\n目标 "+hexMask(module,"target")+"     写回 "+hexMask(module,"echo")+
        (roOk?"     独立回读 ":"     历史回读 ")+hexMask(module,"feedback")+
        "\n回读时间  "+stamp(module,"ro_sample_ms")+"\n物理验证  "+stamp(module,"physical_verified_ms")+
        "\n"+val(field(module,"green_permit"),"reason",""));
    ro->setToolTip(jsonText(field(module,"green_permit")));
    tint(ro,!site?dim:roOk?"#d9f4ee":amber);
    auto status=val(d,"lux_status");
    QString quality=status=="UNCONFIGURED"?"未配置":status=="STALE"?"已过期  ·  历史值":status=="OUT_OF_RANGE"?"越界":
                    status=="WAITING"?"等待采样":status=="NO_LIMITS"?"未设限":status;
    light->setText(quality+"   "+val(d,"lux")+" lx     年龄 "+val(d,"lux_age_ms")+" ms\n最后采样  "+stamp(d,"lux_sample_ms")+
        "\n允许范围  "+val(rtu,"limits_lx")+" lx\n"+val(rtu,"port")+"    站号 "+val(rtu,"slave_id")+
        "    CRC 错误 "+val(rtu,"crc_errors")+"\n"+val(rtu,"error",""));
    if(raw) {
        light->setText((fresh?QString("在线  "):QString("无新读数  "))+
            val(rtu,"raw_value")+"    "+val(d,"lux_age_ms")+" ms\n"+
            val(rtu,"port")+"    站号 "+val(rtu,"slave_id")+"    CRC 错误 "+
            val(rtu,"crc_errors")+"\n"+val(rtu,"error",""));
    }
    tint(light,status=="UNCONFIGURED"?dim:status=="OK"||status=="RAW_OK"?"#d9f4ee":amber);
    light->setToolTip("原始寄存器 "+val(rtu,"words")+"\n协议版本 "+val(rtu,"source_revision")+
                      "\n三档样本 "+val(rtu,"sample_counts")+"\n协议摘要 "+val(rtu,"protocol_sha256"));
    network->setText(field(tcp,"enabled")!=true?"网关未启用":
        (field(tcp,"listening")==true?QString("监听  "):QString("未监听  "))+val(tcp,"bind")+":"+val(tcp,"port")+
        "    单元 "+val(tcp,"unit")+"\n会话 "+val(tcp,"session")+"    快照 "+val(tcp,"serial")+
        "\n最近查询  "+stamp(tcp,"last_query_ms")+"\n最近提交  "+(v.lastId.empty()?"—":"…"+str(v.lastId).right(8))+
        "    拒绝 "+val(tcp,"rejected")+"\n"+val(tcp,"error",""));
    if(raw && field(tcp,"enabled")==true) {
        const bool listening=field(tcp,"listening")==true;
        network->setText((listening?QString("监听  "):QString("未监听  "))+val(tcp,"bind")+":"+val(tcp,"port")+
            "\n允许电脑  "+val(tcp,"allowed_client_ipv4")+
            "\n站号 "+val(tcp,"unit")+"    FC04    起始 0    数量 40"+
            "\n读取 "+val(tcp,"queries")+"    拒绝 "+val(tcp,"rejected")+
            "\n"+(listening?QString("最近  ")+stamp(tcp,"last_query_ms"):val(tcp,"error","等待网络")));
    }
    network->setToolTip("允许上位机  "+val(tcp,"allowed_client_ipv4","未限定")+
        "    地址拒绝 "+val(tcp,"denied_clients")+"\n最近提交  "+str(v.lastId));
}
} // namespace iv
