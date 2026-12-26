#include "common/files.hpp"
#include "inspection/runtime/recovery/backend.hpp"
#include "common/config.hpp"
#include <opencv2/imgcodecs.hpp>
#include <fstream>
#include <iterator>

namespace iv {
namespace {
Json checkImage(Engine& engine,const Json& spec) {
    const auto file=spec.at("image").get<std::string>();
    std::ifstream stream(file,std::ios::binary);
    if(!stream) throw std::runtime_error("无法打开 CPU 备用包自检图片");
    std::string bytes((std::istreambuf_iterator<char>(stream)),std::istreambuf_iterator<char>());
    if(bytes.empty() || sha256(bytes)!=spec.at("sha256"))
        throw std::runtime_error("CPU 备用包自检图片摘要不匹配");
    auto image=cv::imdecode(std::vector<uchar>(bytes.begin(),bytes.end()),
                            cv::IMREAD_COLOR|cv::IMREAD_IGNORE_ORIENTATION);
    if(image.empty()) throw std::runtime_error("无法解码 CPU 备用包自检图片");
    const auto start=monoUs();
    auto observation=engine.observe(image);
    auto r=engine.inspect(image,observation);
    engine.reset();
    if((r.decision!=Decision::OK && r.decision!=Decision::NG) ||
       spec.at("expected")!=name(r.decision) || !r.score || !r.threshold ||
       r.evidence.at("bank").at("backend")!="ort")
        throw std::runtime_error(std::string("CPU 备用包自检未通过，得到 ")+name(r.decision)+" "+r.reason);
    return {{"image_sha256",spec.at("sha256")},{"result",name(r.decision)},
            {"score",*r.score},{"threshold",*r.threshold},{"elapsed_ms",(monoUs()-start)/1000.0}};
}
}

RuntimeBackend loadBackend(const Json& primary,const std::string& fallbackReason) {
    checkConfig(primary);
    if(primary.contains("texture_study"))
        throw std::invalid_argument("共同纹理区配方仅用于离线对照，不能用于工位放行");
    const bool fallback=!fallbackReason.empty();
    auto cfg=fallback?cpuRecipe(primary):primary;
    const std::string selected=captureOnly(cfg)?"capture":
        cfg.at("mode")=="rules"?"opencv-cpu":cfg.at("backend").get<std::string>();
    Json status={{"name",selected},{"degraded",fallback},{"reason",fallbackReason},
                 {"pending",false},{"standby",hasCpuFallback(primary)}};
    std::unique_ptr<Engine> engine;
    if(!captureOnly(cfg)) {
        engine=std::make_unique<Engine>(cfg);
        status["package"]=engine->hash();
        if(fallback) {
            status["self_check"]=checkImage(*engine,primary.at("cpu_fallback").at("self_check"));
            cfg["active_fallback"]=status;
        }
    }
    return {std::move(engine),std::move(cfg),std::move(status)};
}
}
