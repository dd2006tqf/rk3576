#include "common/files.hpp"
#include "common/green_permit.hpp"
#include "common/config.hpp"
#include <fstream>
#include <iterator>
#include <set>

namespace iv {
namespace {
void must(bool condition,const std::string& error) {
    if(!condition) throw std::invalid_argument(error);
}

std::string text(const Json& doc,const std::string& key) {
    const auto& value=doc.at(key).get_ref<const std::string&>();
    must(value.find_first_not_of(" \t\r\n")!=std::string::npos &&
         value.find_first_of("\r\n\t") == std::string::npos && value.find('\0')==std::string::npos,
         "绿灯许可缺少有效字段 "+key);
    return value;
}

int64_t positive(const Json& doc,const char* key) {
    const auto& n=doc.at(key);
    must(n.is_number_integer() && n>0 && n.get<uint64_t>()<=uint64_t(INT64_MAX),
         std::string("绿灯许可要求正整数毫秒数 ")+key);
    return n.get<int64_t>();
}

Json binding(const Json& cfg) {
    const auto& io=cfg.at("io");
    Json info={{"station_id",cfg.at("station_id")},{"hardware",Json::object()}};
    for(auto name:{"interface","node","bitrate","poll_ms","stale_ms","in_place_high","button_high"})
        info[name]=io.at(name);
    info["timeout_ms"]=io.value("timeout_ms",15);
    const auto hardware=io.value("hardware",Json(nullptr));
    for(auto name:{"board_serial","module_id","firmware","wiring_revision"}) {
        info["hardware"][name]=hardware.contains(name)?hardware.at(name):Json(nullptr);
    }
    return info;
}

constexpr const char* assets[]={"wiring_photo","baseline_log","baseline_video","bus_disconnect_log",
                                 "bus_disconnect_video","process_kill_log","process_kill_video"};

void regular(const fs::path& file,bool publishing) {
    must(fs::is_regular_file(fs::symlink_status(file)) && fs::file_size(file)>0,
         "缺少绿灯现场档案或文件为空 "+file.string());
    if(!publishing) return;
    fs::path prefix;
    for(const auto& part:fs::absolute(file)) {
        if(part=="." || part.empty()) continue;
        prefix/=part;
        must((part==".." || part.native().front()!='.') && !fs::is_symlink(fs::symlink_status(prefix)),
             "发布绿灯现场档案不能读取隐藏路径或符号链接");
    }
}

void checkFiles(const fs::path& dir,const Json& files,const CopyPermitFile& copy) {
    std::set<std::string> digests;
    for(const std::string key:assets) {
        const auto& file=files.at(key);
        const auto name=text(file,"file"), hash=text(file,"sha256");
        must(fs::path(name).filename()==name && name.front()!='.' && name!="permit.json",
             "请将绿灯附件放在档案同一目录，file 只填文件名 "+key);
        const auto ext=fs::path(name).extension().string();
        const std::string formats=key=="wiring_photo"?"|.png|.jpeg|.jpg|":
            key.find("_log")!=std::string::npos?"|.log|.txt|.csv|.asc|.pcap|.pcapng|.blf|.candump|":
            "|.mp4|.m4v|.mov|.mkv|.avi|.webm|";
        must(!ext.empty() && ext.find('|')==std::string::npos && formats.find("|"+ext+"|")!=std::string::npos,
             "绿灯附件类型与用途不一致，请使用小写扩展名 "+key);
        auto source=dir/name;
        regular(source,bool(copy));
        must(fileHash(source)==hash,"绿灯附件与记录摘要不一致 "+key);
        must(digests.insert(hash).second,"不同现场记录重复使用同一个附件 "+key);
        if(copy) copy(source,fs::path("config/green-permit")/name,hash);
    }
}

GreenPermit load(const Json& cfg,const CopyPermitFile& copy) {
    const auto& io=cfg.at("io");
    const auto expected=binding(cfg);
    for(const auto& item:expected.at("hardware").items()) text(expected.at("hardware"),item.key());
    const fs::path path=text(io,"green_permit_file");
    regular(path,bool(copy));
    must(fs::file_size(path)<=128*1024,"绿灯许可 JSON 过大");
    std::ifstream input(path,std::ios::binary);
    must(input.is_open(),"无法打开绿灯许可");
    std::string bytes((std::istreambuf_iterator<char>(input)),std::istreambuf_iterator<char>());
    auto hash=sha256(bytes);
    must(!input.bad() && hash==text(io,"green_permit_sha256"),"绿灯许可文件与配方摘要不一致");
    const auto doc=Json::parse(bytes);
    must(doc.at("schema")==1 && doc.at("binding")==expected && doc.at("channel")=="RO1",
         "许可对应的工位、模块、固件、接线或总线参数已变化");
    text(doc,"approved_by");
    const auto verified=positive(doc,"physical_verified_ms");
    must(verified<=utcMs(),"许可确认时间晚于本机当前时间");
    if(!copy) must(verified==positive(io,"physical_verified_ms"),"配方与档案的物理确认时间不同");
    const auto limit=positive(doc,"release_limit_ms");
    auto previous=positive(doc,"limit_set_ms");
    const auto& normal=doc.at("baseline");
    const auto start=positive(normal,"start_ms"),end=positive(normal,"end_ms");
    must(previous<=start && end>start && end-start>limit && end<=verified &&
         normal.at("held_closed")==true,"请先固定释放时限并记录超过时限仍保持吸合的正常通信对照");
    previous=end;
    Json measurements={{"release_limit_ms",limit},{"baseline_ms",end-start}};
    // 两次断联按现场顺序分开记录。计时从最后有效报文起算，精度不足时保留禁用。
    for(const std::string scenario:{"bus_disconnect","process_kill"}) {
        const auto& event=doc.at(scenario);
        const auto last=positive(event,"last_valid_ms");
        const auto opened=positive(event,"opened_ms"),restored=positive(event,"restored_ms");
        const auto uncertainty=positive(event,"uncertainty_ms");
        must(previous<last && last<opened && opened<restored && restored<=verified,
             "失联、触点释放、重连与确认的时间顺序不符 "+scenario);
        must(event.at("module_powered")==true && event.at("unloaded")==true &&
             event.at("closed_before_loss")==true && event.at("autonomous_release")==true &&
             event.at("reenergized_on_reconnect")==false,
             "缺少独立供电、空载、自主释放或重连无误亮记录 "+scenario);
        const auto elapsed=opened-last;
        must(uncertainty<limit && elapsed<=limit-uncertainty,
             "考虑测量误差后无法确认在规定时限内释放 "+scenario);
        measurements[scenario]={{"release_ms",elapsed},{"uncertainty_ms",uncertainty}};
        previous=restored;
    }
    checkFiles(path.parent_path(),doc.at("attachments"),copy);
    if(copy) copy(path,"config/green-permit/permit.json",hash);
    GreenPermit result;
    result.recordSha256=hash;
    result.verifiedMs=verified;
    result.measurements=std::move(measurements);
    return result;
}
} // namespace

Json GreenPermit::summary() const {
    return {{"requested",requested},{"allowed",allowed},{"reason",reason},
            {"bench_pulse_ms",benchPulse?pulseMs:0},
            {"record_sha256",recordSha256.empty()?Json(nullptr):Json(recordSha256)},
            {"physical_verified_ms",verifiedMs?Json(verifiedMs):Json(nullptr)},
            {"measurements",measurements}};
}

GreenPermit readGreenPermit(const Json& cfg) {
    GreenPermit status;
    try {
        status.reason=cfg.value("bench",false)?"Y1 待核验断线和强退后的触点释放":"未申请实体绿灯许可";
        if(cfg.contains("io") && cfg.at("io").contains("bench_y1")) {
            checkConfig(cfg);
            const auto& trial=cfg.at("io").at("bench_y1");
            std::ifstream board("/proc/device-tree/serial-number",std::ios::binary);
            std::string serial;
            must(bench(cfg) && std::getline(board,serial,'\0') && !serial.empty() &&
                 trial.at("board_serial")==serial,"试用提示灯与本机开发板序列号不符");
            status.reason="操作人观察 · 未计时 · 仅提示 OK，禁止放行";
            status.benchPulse=true;
            return status;
        }
        if(cfg.at("profile")!="industrial" || cfg.at("io").at("green_verified")!=true) return status;
        status.requested=true;
        auto permit=load(cfg,{});
        if(cfg.value("bench",false)) {
            std::ifstream board("/proc/device-tree/serial-number",std::ios::binary);
            std::string serial;
            must(std::getline(board,serial,'\0') && !serial.empty() &&
                 cfg.at("io").at("hardware").at("board_serial")==serial,
                 "Y1 许可与本机开发板序列号不符或无法核对");
        }
        permit.requested=permit.allowed=true;
        return permit;
    } catch(const std::exception& e) {
        status.reason=std::string("实体绿灯已禁用，")+e.what();
        return status;
    }
}

Json greenPermitTemplate(const Json& cfg) {
    Json scenario={{"last_valid_ms",nullptr},{"opened_ms",nullptr},{"restored_ms",nullptr},
                   {"uncertainty_ms",nullptr},{"module_powered",nullptr},{"unloaded",nullptr},
                   {"closed_before_loss",nullptr},{"autonomous_release",nullptr},
                   {"reenergized_on_reconnect",nullptr}};
    Json attachments=Json::object();
    for(const auto name:assets) attachments[name]={{"file",nullptr},{"sha256",nullptr}};
    return {{"schema",1},{"channel","RO1"},{"binding",binding(cfg)},{"approved_by",nullptr},
            {"physical_verified_ms",nullptr},{"release_limit_ms",nullptr},{"limit_set_ms",nullptr},
            {"baseline",{{"start_ms",nullptr},{"end_ms",nullptr},{"held_closed",nullptr}}},
            {"bus_disconnect",scenario},{"process_kill",scenario},{"attachments",attachments}};
}

void packageGreenPermit(Json& cfg,const CopyPermitFile& copy) {
    auto& io=cfg.at("io");
    io.erase("bench_y1");
    if(io.value("package_green_evidence",false)) {
        must(bool(copy),"未提供现场证据打包方法");
        auto record=load(cfg,copy);
        io["green_permit_file"]="config/green-permit/permit.json";
        io["green_permit_sha256"]=record.recordSha256;
    } else {
        io["green_permit_file"]=nullptr;
        io["green_permit_sha256"]=nullptr;
    }
    io["package_green_evidence"]=false;
    io["green_verified"]=false;
    io["physical_verified_ms"]=nullptr;
}
} // namespace iv
