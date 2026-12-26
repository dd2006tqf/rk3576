#include "common/files.hpp"
#include "common/config.hpp"
#include <arpa/inet.h>
#include <array>

namespace iv {
Json cpuRecipe(const Json& primary) {
    if(!hasCpuFallback(primary) || primary.at("backend")!="rknn" ||
       (primary.at("mode")!="bank" && primary.at("mode")!="fusion") || primary.contains("texture_study"))
        throw std::invalid_argument("只有 RKNN 工位检测包可配置 ORT 备用包");
    const auto& standby=primary.at("cpu_fallback");
    const auto& probe=standby.at("self_check");
    auto digest=[](const Json& j) {
        const auto& s=j.get_ref<const std::string&>();
        return s.size()==64 && s.find_first_not_of("0123456789abcdef")==std::string::npos;
    };
    fs::path dir=standby.at("model_dir").get<std::string>();
    if(dir.empty() || dir==fs::path(primary.at("model_dir").get<std::string>()) ||
       !digest(standby.at("package_sha256")) || !digest(probe.at("sha256")) ||
       probe.at("image").get<std::string>().empty() ||
       (probe.at("expected")!="OK" && probe.at("expected")!="NG"))
        throw std::invalid_argument("请绑定独立的 CPU 包以及有已知判定的自检图");
    Json cfg=primary;
    cfg.erase("cpu_fallback");
    cfg["backend"]="ort";
    cfg["model_dir"]=dir.string();
    cfg["bank"]["features"]=(dir/"features.onnx").string();
    cfg["bank"]["package_sha256"]=standby.at("package_sha256");
    return cfg;
}

void checkConfig(const Json& cfg) {
    if(cfg.contains("io") && cfg.at("io").contains("bench_y1") && !bench(cfg))
        throw std::invalid_argument("试用提示灯仅适用于本地像素台架");
    if(cfg.value("bench",false) && !bench(cfg))
        throw std::invalid_argument("试运行配方只供像素试运行版使用");
    if(cfg.contains("bench_specs") && !bench(cfg))
        throw std::invalid_argument("多规格像素配方仅用于台架");
    if(bench(cfg)) {
        const auto& io=cfg.at("io");
        const auto& camera=cfg.at("camera");
        const auto& net=cfg.at("tcp");
        if(net.at("enabled").get<bool>()) {
            // A bench must explicitly name both endpoints. Never expose it on all interfaces.
            auto localAddress=[](const Json& j) {
                if(!j.is_string()) return false;
                const auto& ip=j.get_ref<const std::string&>();
                in_addr addr{};
                if(ip.find('\0')!=std::string::npos || inet_pton(AF_INET,ip.c_str(),&addr)!=1) return false;
                const auto n=ntohl(addr.s_addr);
                return (n>>24)==10 || (n>>20)==0xac1 || (n>>16)==0xc0a8 || (n>>24)==127;
            };
            if(!net.contains("allowed_client_ipv4") || !localAddress(net.at("bind")) ||
               !localAddress(net.at("allowed_client_ipv4")) || net.at("port")!=1502 || net.at("unit")!=1)
                throw std::invalid_argument("试运行网关须指定本机和唯一上位机的内网地址、端口 1502 和站号 1");
        }
        // Only the installed station may reference a local, independently checked permit.
        if(!io.at("green_verified").is_boolean() || io.at("package_green_evidence")!=false)
            throw std::invalid_argument("台架绿灯许可开关或发布设置无效");
        if(io.at("green_verified")==true) {
            if(io.at("green_permit_file")!="config/green-permit/permit.json" ||
               !io.at("green_permit_sha256").is_string() || !io.at("physical_verified_ms").is_number_integer())
                throw std::invalid_argument("启用 Y1 需要本机绿灯许可、摘要和实测时间");
        } else if(!io.at("green_permit_file").is_null() || !io.at("green_permit_sha256").is_null() ||
                  !io.at("physical_verified_ms").is_null()) {
            throw std::invalid_argument("未启用 Y1 时请清空绿灯许可引用");
        }
        if(io.contains("bench_y1")) {
            // 仅给操作人确认的 12 V 指示灯短提示。不能替代正式许可或作为许可失败的备用路径。
            const auto& trial=io.at("bench_y1");
            auto base=cfg;
            base.at("io").erase("bench_y1");
            if(io.at("green_verified")!=false || cfg.at("version")!="PIXEL-2" ||
               cfg.contains("replay_input") || !trial.is_object() || trial.size()!=5 ||
               trial.at("mode")!="ok-pulse-2s" || trial.at("load")!="12V-green-lamp-only" ||
               trial.at("basis")!="operator-observed-untimed" ||
               !trial.at("board_serial").is_string() || trial.at("board_serial")=="" ||
               trial.at("config_sha256")!=sha256(base.dump()))
                throw std::invalid_argument("Y1 试用仅允许本机已确认的灯具和原配方");
        }
        if(!industrial(cfg) || cfg.at("mode")!="rules" || cfg.at("station_id")!="OK3576-BENCH" ||
           cfg.at("version")!=(cfg.contains("bench_specs")?"PIXEL-2":"PIXEL-1") || cfg.at("recipe_id")!="R01" ||
           runtime(cfg)!="data/bench" || cfg.at("rules_dir")!="models/pixel" ||
           cfg.at("alignment").at("contour_model")!="hexagon-v2" ||
           !cfg.at("calibration_file").is_null() || !cfg.at("calibration_sha256").is_null() ||
           io.at("node")!=1 || io.at("interface")!="can0" || io.at("bitrate")!=250000 ||
           io.at("in_place_high")!=true || io.at("button_high")!=true ||
           camera.at("device")!="/dev/v4l/by-id/usb-Suyin_HD_Camera_200910120001-video-index0" ||
           camera.at("width")!=1280 || camera.at("height")!=720 ||
           camera.at("controls").at("exposure_auto")!=3 || camera.at("controls").at("white_balance_auto")!=1)
            throw std::invalid_argument("像素试运行仅支持本工位的相机、塔灯和蜂鸣器配置");
    }
    if(hasCpuFallback(cfg)) cpuRecipe(cfg);
    for (auto key:{"recipe_id","version","station_id"})
        if (cfg.at(key).get<std::string>().empty()) throw std::runtime_error(std::string("缺少 ")+key);
    auto mode=cfg.at("mode").get<std::string>();
    if (mode!="capture" && mode!="rules" && mode!="bank" && mode!="fusion")
        throw std::runtime_error("未知检测模式");
    if (!industrial(cfg) && cfg.at("profile")!="vision") throw std::runtime_error("未知工位类型");
    if (industrial(cfg) && captureOnly(cfg)) throw std::runtime_error("采样请使用 vision 模式");
    if(cfg.contains("tcp") && cfg.at("tcp").contains("allowed_client_ipv4")) {
        const auto& client=cfg.at("tcp").at("allowed_client_ipv4");
        in_addr addr{};
        if(!client.is_string() || client.get_ref<const std::string&>().find('\0')!=std::string::npos ||
           inet_pton(AF_INET,client.get_ref<const std::string&>().c_str(),&addr)!=1 ||
           (ntohl(addr.s_addr)>>24)==0 || ntohl(addr.s_addr)>=0xe0000000u)
            throw std::runtime_error("tcp.allowed_client_ipv4 需填写单个上位机 IPv4 单播地址");
    }
    auto& c=cfg.at("camera");
    if(!c.at("width").is_number_integer() || !c.at("height").is_number_integer() ||
       !c.at("device").is_string() || (c.contains("controls") && !c.at("controls").is_object()) ||
       c.value("warmup_frames",20)<0)
        throw std::runtime_error("相机节点、分辨率、控制项或预热帧数无效");
    if(c.contains("fps") && (!c.at("fps").is_number_integer() || c.at("fps")<1 || c.at("fps")>UINT32_MAX))
        throw std::runtime_error("相机帧率必须是正整数");
    const auto transfer=c.value("transfer","direct");
    if(transfer=="rga" || transfer=="rga_pair") {
        if(c.at("format")!="YUYV" || (transfer=="rga_pair" && !captureOnly(cfg)))
            throw std::runtime_error("RGA 输入要求 YUYV，双图采集仅用于 capture 模式");
    } else if(transfer!="direct" && transfer!="copy_async")
        throw std::runtime_error("未知采集传输模式");
    int w=c.at("width"), h=c.at("height");
    if (w<1 || h<1 || w>8192 || h>8192 || (c.at("format")!="MJPG" && c.at("format")!="YUYV"))
        throw std::runtime_error("相机分辨率或格式不支持");
    auto roi=cfg.at("roi_xywh").get<std::vector<int>>();
    if (roi.size()!=4 || roi[0]<0 || roi[1]<0 || roi[2]<=0 || roi[3]<=0 || roi[0]>w-roi[2] || roi[1]>h-roi[3])
        throw std::runtime_error("检测区超出画面");
    auto& g=cfg.at("gate");
    for (auto k:{"clear_frames","stable_frames","quality_timeout_ms","max_gap_ms","inference_timeout_ms","camera_timeout_ms"})
        if (!g.at(k).is_number_integer() || g.at(k).get<int>()<1)
            throw std::runtime_error(std::string("无效门限 ")+k);
    auto& storage=cfg.at("storage");
    if (runtime(cfg).empty() || storage.at("min_free_mib").get<int>()<1 || storage.at("ok_retention_days").get<int>()<1)
        throw std::runtime_error("请设置存储目录、可用空间下限和留存天数");
    if (!captureOnly(cfg)) {
        if (c.at("device").get<std::string>().empty() || c.at("device")=="auto" ||
            c.value("identity","").empty() || !c.at("controls").is_object() || c.at("controls").empty())
            throw std::runtime_error("检测必须绑定采集节点、设备身份和已锁定的控制项");
    }
}
} // namespace iv
