#include "camera/replay/frame_log.hpp"

namespace iv {
namespace {
constexpr const char* columns[]={
    "session_id","frame_id","fourcc","width","height","bytesperline","bytesused","seq_gap",
    "bad_frame","preview_skipped","dq_to_q_ms","decode_ms","csc_ms","copy_calls","copy_bytes",
    "transform_out_bytes","path","fallback_reason"
};

std::string cell(const Json& value) {
    if(value.is_null()) return {};
    if(value.is_boolean()) return value.get<bool>()?"1":"0";
    if(value.is_number()) return value.dump();
    const auto& text=value.get_ref<const std::string&>();
    if(text.find_first_of("\r\n")!=std::string::npos || text.find('\0')!=std::string::npos)
        throw std::invalid_argument("采集日志字段不能含换行或空字符");
    if(text.find_first_of(",\"")==std::string::npos) return text;
    std::string result="\"";
    for(char c:text) {
        if(c=='"') result+='"';
        result+=c;
    }
    return result+'"';
}
} // namespace

std::string captureHeader() {
    std::string line="run_id";
    for(auto key:columns) { line+=','; line+=key; }
    return line+'\n';
}

std::string captureRow(const std::string& run,const Json& capture) {
    auto line=cell(run);
    for(auto key:columns) {
        line+=',';
        auto it=capture.find(key);
        if(it!=capture.end()) line+=cell(*it);
    }
    return line+'\n';
}
} // namespace iv
