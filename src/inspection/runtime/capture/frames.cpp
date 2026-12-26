#include "inspection/runtime/capture/capture_session.hpp"
#include "camera/replay/frame_log.hpp"
#include "common/csv_file.hpp"

namespace iv {
void CaptureSession::capture(const Json& data) {
    auto record=std::make_shared<const Json>(data);
    std::lock_guard<std::mutex> lock(traceMutex);
    recent.push_back({std::move(record)});
    if(recent.size()>4096) {
        recent.pop_front();
        ++discarded;
    }
}

void CaptureSession::previewed(const Frame& frame) {
    std::lock_guard<std::mutex> lock(traceMutex);
    bool matched=false;
    for(auto it=recent.rbegin();it!=recent.rend();++it) {
        const auto& record=*it->data;
        if(record.at("session_id")!=frame.session) break;
        const auto& seq=record.at("frame_id");
        if(!seq.is_number_integer()) continue;
        if(!matched) {
            if(seq!=frame.seq) continue;
            matched=true;
            it->preview=0;
            ++it->copies;
            it->bytes+=frame.bgr.total()*frame.bgr.elemSize();
        } else {
            // 只有主界面已收到更新的帧，才能确定中间的帧被跳过。
            if(it->preview>=0) break;
            it->preview=1;
        }
    }
}

Json CaptureSession::exportFrames(const std::string& run,const fs::path& file) {
    if(file.filename().empty() || file.native().find('\0')!=std::string::npos)
        throw std::invalid_argument("请选择采集 CSV 文件名");
    std::deque<Entry> rows;
    uint64_t expired;
    {
        std::lock_guard<std::mutex> lock(traceMutex);
        rows=recent;
        expired=discarded;
    }
    if(rows.empty()) throw std::runtime_error("当前运行尚无相机出队记录");
    CsvFile out(file.parent_path());
    out.write(captureHeader());
    for(const auto& e:rows) {
        Json data=*e.data;
        if(e.preview>=0) data["preview_skipped"]=e.preview;
        data["copy_calls"]=data.value("copy_calls",uint64_t{})+e.copies;
        data["copy_bytes"]=data.value("copy_bytes",uint64_t{})+e.bytes;
        out.write(captureRow(run,data));
    }
    out.publish(file);
    return {{"path",file.string()},{"run_id",run},{"rows",rows.size()},{"discarded",expired},{"scope","capture"}};
}
}
