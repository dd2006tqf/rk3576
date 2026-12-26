#include "common/files.hpp"
#include "storage/internal.hpp"
#include <algorithm>
#include <cerrno>
#include <fcntl.h>
#include <iostream>
#include <sys/stat.h>
#include <system_error>
#include <unistd.h>

namespace iv {
using namespace store_detail;
namespace {
constexpr size_t maxBytes=4*1024*1024;
constexpr int fileCount=5;
struct Output {
    int fd;
    explicit Output(const fs::path& file)
        :fd(::open(file.c_str(),O_WRONLY|O_APPEND|O_CREAT|O_NOFOLLOW|O_CLOEXEC|O_NONBLOCK,0600)) {
        if(fd<0) throw std::system_error(errno,std::generic_category(),"打开运行日志");
    }
    ~Output() {::close(fd);}
    void append(const std::string& bytes) {
        struct stat st{};
        if(::fstat(fd,&st)!=0 || !S_ISREG(st.st_mode) || st.st_nlink!=1)
            throw std::runtime_error("运行日志必须为独立文件");
        size_t offset=0;
        while(offset<bytes.size()) {
            auto n=::write(fd,bytes.data()+offset,bytes.size()-offset);
            if(n<0 && errno==EINTR) continue;
            if(n<=0) throw std::system_error(errno,std::generic_category(),"写入运行日志");
            offset+=size_t(n);
        }
    }
};
}

Json Store::beginRun(const Json& health,const Json& release) {
    const auto rows=query(R"(SELECT details_json FROM device_events WHERE device='process'
                     AND event_code IN ('RUN_START','RUN_STOP') ORDER BY event_id DESC LIMIT 1)");
    const auto prev=rows.empty()?Json::object():Json::parse(rows.front().at("details_json").get<std::string>());
    const auto boot=health.at("boot_id").get<std::string>();
    const auto priorBoot=prev.value("boot_id","");
    const bool changed=!boot.empty() && !priorBoot.empty() && boot!=priorBoot;
    const bool unclean=!rows.empty() && prev.value("code","")!="RUN_STOP";
    runId=health.at("run_id").get<std::string>();
    Json start={{"device","process"},{"code","RUN_START"},{"utc_ms",utcMs()},{"mono_ms",health.at("start_mono_ms")},
                {"run_id",runId},{"boot_id",boot},{"previous_run_id",prev.value("run_id","")},
                {"previous_boot_id",priorBoot},{"previous_utc_ms",prev.value("utc_ms",Json(nullptr))},
                {"restart_reason",rows.empty()?"no_previous_record":unclean?"missing_stop":
                                  changed?"new_boot":"orderly_restart"},
                {"boot_changed",boot.empty() || priorBoot.empty()?Json(nullptr):Json(changed)},
                {"requires_confirmation",unclean || prev.value("requires_confirmation",false)},
                {"release",release}};
    // 在恢复旧事务之前留下本次启动标记，恢复途中断电也能追踪。
    log(start);
    return start;
}

Json Store::logStatus() const {
    std::lock_guard<std::mutex> lock(logMutex);
    return {{"directory",(root/"logs").string()},{"max_bytes",maxBytes},{"files",fileCount},
            {"dropped_lines",droppedLines},{"last_error",lastLogError},
            {"deferred_events",deferredCount},{"reconciled_events",restoredEvents},{"stderr_only",overflowEvents}};
}

void Store::mirror(const Json& event) {
    const auto dir=root/"logs";
    fs::create_directory(dir);
    if(!fs::is_directory(fs::symlink_status(dir))) throw std::runtime_error("无效运行日志目录");
    auto file=[&](int i){return dir/(i?"events."+std::to_string(i)+".jsonl":std::string("events.jsonl"));};
    auto line=event.dump(-1,' ',false,Json::error_handler_t::replace)+"\n";
    if(line.size()>maxBytes) throw std::runtime_error("事件大于日志文件上限，完整内容保存在数据库");
    auto active=file(0);
    auto status=fs::symlink_status(active);
    if(fs::exists(status)) {
        if(!fs::is_regular_file(status)) throw std::runtime_error("运行日志路径异常");
        if(fs::file_size(active)>maxBytes-line.size())
            for(int i=fileCount-1;i>0;--i)
                if(fs::is_regular_file(fs::symlink_status(file(i-1)))) fs::rename(file(i-1),file(i));
    }
    Output(active).append(line);
}

// 只用于工位自身的运行事件。复核和用户操作仍由调用者按原请求处理。
void Store::record(Json e) {
    if(!e.contains("utc_ms")) e["utc_ms"]=utcMs();
    if(!e.contains("run_id") && !runId.empty()) e["run_id"]=runId;
    e["event_uid"]=uid();
    try {
        if(!deferred.empty()) throw std::runtime_error("有未入库的运行事件，等待恢复对账");
        log(e);
    } catch(...) {
        std::cerr<<"IV_PENDING_EVENT "<<e.dump()<<'\n';
        std::lock_guard<std::mutex> lock(logMutex);
        if(deferred.size()<1024) deferred.push_back(std::move(e));
        else ++overflowEvents;
        deferredCount=deferred.size();
        throw;
    }
}

void Store::reconcileEvents() {
    // 唯一写线程串行调用。即使 COMMIT 返回错误也可能已提交，先在同一毫秒的事件中核对原始载荷。
    while(!deferred.empty()) {
        const auto& e=deferred.front();
        auto existing=query("SELECT event_id FROM device_events WHERE device=? AND utc_ms=? "
                            "AND event_code=? AND details_json=? LIMIT 1",
                            {e.at("device"),e.at("utc_ms"),e.at("code"),e.dump()});
        if(existing.empty()) log(e);
        deferred.pop_front();
        std::lock_guard<std::mutex> lock(logMutex);
        deferredCount=deferred.size();
        ++restoredEvents;
    }
}

void Store::log(const Json& input) {
    Json e=input;
    if(!e.contains("utc_ms")) e["utc_ms"]=utcMs();
    if(!e.contains("run_id") && !runId.empty()) e["run_id"]=runId;
    Transaction tr(db);
    const auto& code=e.at("code");
    const auto id=e.value("inspection_id","");
    if(code=="MISSING" && e.at("device")=="storage") {
        query("UPDATE inspections SET image_state='MISSING' WHERE inspection_id=? AND image_state='READY'",{id});
    } else if(code=="VIDEO_LINKED") {
        validId(id);
        const auto& ref=e.at("video_ref").get_ref<const std::string&>();
        if(ref.size()>512 || ref.find_first_not_of(" \t")==std::string::npos ||
           ref.find_first_of("\r\n\t")!=std::string::npos || ref.find('\0')!=std::string::npos)
            throw std::invalid_argument("请填写有效的录像编号或相对路径");
        query("UPDATE cycle_timings SET video_ref=? WHERE inspection_id=? AND video_ref IS NOT ?",
              {ref,id,ref});
        if(sqlite3_changes(db)!=1) throw std::runtime_error("没有对应周期或录像引用未变更");
    } else if(code=="CYCLE_OPEN") {
        query(R"(INSERT INTO cycle_timings(run_id,cycle,started_ms,recipe_version,di_us,lux,lux_age_ms)
                 VALUES(?,?,?,?,?,?,?))",
              {e.at("run_id"),e.at("cycle"),e.at("utc_ms"),e.at("version"),e.at("di_us"),e.at("lux"),e.at("lux_age_ms")});
    } else if(code=="CYCLE_CANCELLED" || code=="CYCLE_FAILED") {
        query("UPDATE cycle_timings SET output_valid=0,reason=? WHERE run_id=? AND cycle=? AND output_valid IS NULL",
              {e.at("reason"),e.at("run_id"),e.at("cycle")});
    } else if(code=="COMMITTED") {
        query("UPDATE cycle_timings SET commit_us=? WHERE inspection_id=? AND commit_us IS NULL",{e.at("run_us"),id});
    } else if(code=="RESULT_READBACK") {
        query("UPDATE cycle_timings SET ro_readback_us=? WHERE inspection_id=? AND ro_readback_us IS NULL",{e.at("run_us"),id});
    } else if(code=="UI_SHOWN") {
        query("UPDATE cycle_timings SET ui_us=? WHERE inspection_id=? AND ui_us IS NULL",{e.at("run_us"),id});
    } else if(code=="RESULT_VISIBLE") {
        // 记录本件是否曾取得输出资格。正常取走不改写当时的资格。
        query("UPDATE cycle_timings SET output_valid=1 WHERE inspection_id=? AND output_valid IS NULL",{id});
    } else if((code=="HISTORY_ONLY" || code=="OUTPUT_REVOKED") && !id.empty()) {
        query("UPDATE cycle_timings SET output_valid=0,reason=? WHERE inspection_id=? AND output_valid IS NULL",
              {e.at("reason"),id});
    }
    query(R"(INSERT INTO device_events(utc_ms,device,event_code,session_id,inspection_id,details_json)
              VALUES(?,?,?,?,NULLIF(?,''),?))",
          {e.value("utc_ms",utcMs()),e.at("device"),code,e.value("session_id",""),id,e.dump()});
    tr.commit();
    // 数据库仍是事实来源。镜像写入失败不可重放已经提交的事务。
    if(!runId.empty()) {
        try {mirror(e);}
        catch(const std::exception& ex) {std::lock_guard<std::mutex> lock(logMutex);++droppedLines;lastLogError=ex.what();}
    }
}
} // namespace iv
