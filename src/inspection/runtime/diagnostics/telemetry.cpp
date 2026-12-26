#include "inspection/runtime/diagnostics/telemetry.hpp"
#include <algorithm>
#include <fstream>
#include <cctype>
#include <sstream>
#include <sys/resource.h>

namespace iv {
void RequestActivity::begin(const std::string& key) {
    peak=std::max(peak,++pending);
    if(key==lastFailure && !key.empty()) {
        ++retries;
        lastFailure.clear();
    }
}

void RequestActivity::finish(const std::string& key,bool success) {
    --pending;
    if(success) ++completed;
    else {
        ++failed;
        lastFailure=key;
    }
}

Json RequestActivity::status() const {
    return {{"pending",pending},{"high_watermark",peak},{"completed",completed},{"failed",failed},
            {"cancelled",cancelled},{"retries",retries}};
}

void CaptureTime::add(const std::string& id,int64_t timestamp,int timeout) {
    if(!frames || session!=id) {
        ++sessions;
        session=id;
    } else if(timestamp>last) {
        const auto dt=timestamp-last;
        if(dt<timeout) observedMs+=dt;
        else {++gaps;gapMs+=dt;}
    }
    ++frames;
    last=timestamp;
}
Json CaptureTime::snapshot(bool playback) const {
    return {{"source",playback?"playback":"camera"},{"frames",frames},{"sessions",sessions},
            {"gaps",gaps},{"gap_ms",gapMs},{"observed_ms",frames>sessions?Json(observedMs):Json(nullptr)}};
}

Json resources(const fs::path& root) {
    Json result={{"rss_kib",nullptr},{"threads",nullptr},{"fd_count",nullptr},
                 {"free_bytes",nullptr},{"temperature_c",nullptr},{"peak_rss_kib",nullptr},
                 {"cpu_us",nullptr},{"sample_mono_us",monoUs()}};
    struct rusage usage{};
    if(::getrusage(RUSAGE_SELF,&usage)==0) {
        const auto micros=[](timeval v){return int64_t(v.tv_sec)*1000000+v.tv_usec;};
        result["cpu_us"]=micros(usage.ru_utime)+micros(usage.ru_stime);
    }
    std::ifstream status("/proc/self/status");
    std::string line;
    while(std::getline(status,line)) {
        std::istringstream row(line);
        std::string key;
        uint64_t n;
        if(!(row>>key>>n)) continue;
        if(key=="VmHWM:") result["peak_rss_kib"]=n;
        if(key=="VmRSS:") result["rss_kib"]=n;
        if(key=="Threads:") result["threads"]=n;
    }
    std::error_code ec;
    int count=0;
    for(fs::directory_iterator i("/proc/self/fd",ec),end;!ec&&i!=end;i.increment(ec)) ++count;
    if(!ec && count) result["fd_count"]=count-1;
    auto space=fs::space(root,ec);
    if(!ec) result["free_bytes"]=space.available;
    for(fs::directory_iterator i("/sys/class/thermal",ec),end;!ec&&i!=end;i.increment(ec)) {
        auto dir=i->path();
        if(dir.filename().string().rfind("thermal_zone",0)!=0) continue;
        std::string type;
        int milli;
        if(std::getline(std::ifstream(dir/"type"),type) && !type.empty() &&
            std::ifstream(dir/"temp")>>milli)
            result["temperature_c"][dir.filename().string()]={{"sensor",type},{"value",milli/1000.0}};
    }
    return result;
}

// 从提交后的单次采样中选取 CPU / SoC 热区的最高温度，保留来源供诊断。
Json processSample(const fs::path& root) {
    Json sample={{"rss_mib",nullptr},{"temp_c",nullptr},{"temp_sensor",nullptr}};
    try {
        auto data=resources(root);
        if(data.at("peak_rss_kib").is_number()) sample["peak_rss_mib"]=data.at("peak_rss_kib").get<double>()/1024.0;
        for(auto key:{"cpu_us","sample_mono_us","threads","fd_count","free_bytes"}) sample[key]=data.at(key);
        if(data.at("rss_kib").is_number()) sample["rss_mib"]=data.at("rss_kib").get<double>()/1024.0;
        for(const auto& zone:data.at("temperature_c")) {
            auto sensor=zone.at("sensor").get<std::string>();
            for(char& c:sensor) c=char(std::tolower(static_cast<unsigned char>(c)));
            if(sensor.find("cpu")==std::string::npos && sensor.find("soc")==std::string::npos) continue;
            if(sample.at("temp_c").is_null() || zone.at("value")>sample.at("temp_c")) {
                sample["temp_c"]=zone.at("value");
                sample["temp_sensor"]=zone.at("sensor");
            }
        }
    } catch(const std::exception&) {
        // 系统监控不可用不改变已提交的判定。
    }
    return sample;
}
}
