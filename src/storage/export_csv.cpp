#include "storage/internal.hpp"
#include "common/csv_file.hpp"
#include <algorithm>
#include <cstring>

namespace iv {
using namespace store_detail;
namespace {
void appendCsv(std::string& line,const Json& value) {
    if(!line.empty()) line+=',';
    if(value.is_null()) return;
    if(value.is_boolean()) {line+=value.get<bool>()?"1":"0";return;}
    if(value.is_number()) {
        line+=value.dump();
        return;
    }
    const auto& text=value.get_ref<const std::string&>();
    line+='"';
    // 仅对文本加保护前缀。表格软件可能忽略前导空白和字节序标记。
    size_t start=0;
    while(start<text.size()) {
        if(static_cast<unsigned char>(text[start])<=32) ++start;
        else if(text.compare(start,3,"\xef\xbb\xbf")==0) start+=3;
        else break;
    }
    if(text.find_first_of("\r\n\t")<start ||
       (start<text.size() && (std::strchr("=+-@",text[start]) ||
        text.compare(start,3,"＝")==0 || text.compare(start,3,"＋")==0 ||
        text.compare(start,3,"－")==0 || text.compare(start,3,"＠")==0)))
        line+='\'';
    for(char c:text) {
        if(c=='"') line+='"';
        line+=c;
    }
    line+='"';
}

constexpr auto performanceHeader=
    "run_id,inspection_id,session_id,frame_id,part_id,model_version,backend,queue_ms,reserve_ms,"
    "align_ms,rules_ms,feature_ms,search_ms,decision_ms,commit_ms,lock_to_commit_ms,lock_to_paint_ms,"
    "status,rss_mib,temp_c,peak_rss_mib,process_cpu_us,sample_mono_us,threads,fd_count,free_bytes,"
    "first_after_load,timed_out,late_commit,invalidated_at";

// 保留未建单、未提交的周期。沿用原始证据与提交事件，兼容没有 JSON1 的板端 SQLite。
std::string performanceRow(sqlite3_stmt* q) {
    std::string line;
    for(int i=0;i<6;++i) appendCsv(line,columnValue(q,i));
    auto object=[&](int i) {
        auto raw=columnValue(q,i);
        return raw.is_string()?Json::parse(raw.get_ref<const std::string&>()):Json::object();
    };
    auto evidence=object(9);
    auto event=object(10);
    auto field=[&](const Json& source,const char* path) {
        Json::json_pointer key(path);
        if(source.contains(key)) appendCsv(line,source.at(key));
        else line+=',';
    };
    field(event,"/performance/backend");
    field(evidence,"/queue_ms");
    // 老记录的 reserve_ms 包含初始等待，不能直接用作新版分段数据。
    if(evidence.contains("initial_queue_ms")) field(evidence,"/reserve_ms");
    else line+=',';
    for(const auto path:{"/quality/align_ms","/rules/compute_ms","/bank/extract_ms",
                         "/bank/search_ms","/decision_ms"}) field(evidence,path);
    field(event,"/performance/commit_ms");
    for(int i=6;i<=8;++i) appendCsv(line,columnValue(q,i));
    field(event,"/performance/rss_mib");
    field(event,"/performance/temp_c");
    for(auto key:{"/performance/peak_rss_mib","/performance/cpu_us","/performance/sample_mono_us",
                  "/performance/threads","/performance/fd_count","/performance/free_bytes",
                  "/first_after_load","/timed_out","/late_commit","/invalidated_at"}) field(event,key);
    return line;
}
} // namespace

Json Store::exportCsv(const Filter& filter,const fs::path& path,Report type) {
    if(type==Report::Capture) throw std::invalid_argument("采集数据由相机会话提供");
    const bool cycles=type==Report::Cycles;
    const bool rework=type==Report::Rework;
    const bool performance=type==Report::Performance;
    if(path.filename().empty() || path.native().find('\0')!=std::string::npos)
        throw std::invalid_argument("请选择 CSV 文件名");
    if(fs::exists(path)) throw std::runtime_error("导出目标已存在，请更换文件名");
    const auto exported=utcMs();
    Filter f=filter;
    f.end=std::min(f.end,exported+1);
    // 一个只读语句固定检查记录与复核记录的同一版本，逐行写出，不使用界面页码。
    const std::string sql=rework?reworkByPart+" ORDER BY repeat_count DESC,i.part_id":
        performance?R"(SELECT c.run_id,c.inspection_id,i.session_id,i.frame_id,
        i.part_id,i.model_hash,(c.commit_us-c.lock_us)/1000.0,(c.ui_us-c.lock_us)/1000.0,
        coalesce(i.result,CASE WHEN c.reason IS NULL THEN 'PENDING' ELSE 'CANCELLED' END),
        i.evidence_json,(SELECT e.details_json FROM device_events e WHERE e.inspection_id=c.inspection_id
        AND e.event_code='COMMITTED' ORDER BY e.event_id DESC LIMIT 1))"+cyclesFrom+
        " ORDER BY c.started_ms,c.run_id,c.cycle":
        cycles?R"(SELECT c.run_id,c.cycle,c.inspection_id,c.di_us,c.lock_us,c.commit_us,
        c.ro_readback_us,c.ui_us,c.lux,c.lux_age_ms,i.result,c.output_valid,
        coalesce(c.reason,i.reason) AS reason,c.video_ref)"+cyclesFrom+" ORDER BY c.started_ms,c.run_id,c.cycle":
        R"(SELECT i.inspection_id,i.part_id,i.captured_ms,
        strftime('%Y-%m-%dT%H:%M:%fZ',i.captured_ms/1000.0,'unixepoch') AS captured_utc,
        i.finished_ms,i.session_id,i.frame_id,i.recipe_version,i.algorithm,i.model_hash,
        i.score AS model_score,i.threshold AS model_threshold,i.result,i.reason,
        r.review_id,r.reviewed_ms,r.reviewer,r.decision AS review_decision,r.reason AS review_reason,
        i.image_state,s.profile,s.trigger_kind,s.io_session,s.di_mask,s.ro_mask,
        s.di_sample_ms,s.di_age_ms,s.lux,s.lux_sample_ms,s.lux_age_ms,s.lux_status,
        i.evidence_json)"+latest+
        " LEFT JOIN device_snapshots s ON s.inspection_id=i.inspection_id "+where+
        " ORDER BY i.captured_ms DESC,i.inspection_id DESC";
    sqlite3_stmt* q=nullptr;
    check(db,sqlite3_prepare_v2(db,sql.c_str(),-1,&q,nullptr));
    std::unique_ptr<sqlite3_stmt,decltype(&::sqlite3_finalize)> statement(q,sqlite3_finalize);
    bindValues(db,q,args(f));
    struct Field { const char* name; Json::json_pointer key; };
    static const Field fields[]={
        {"backend",Json::json_pointer("/bank/backend")},
        {"scratch_score",Json::json_pointer("/rules/scratch/score")},
        {"scratch_threshold",Json::json_pointer("/rules/scratch/threshold")},
        {"dent_score",Json::json_pointer("/rules/dent/score")},
        {"dent_threshold",Json::json_pointer("/rules/dent/threshold")},
        {"chip_score",Json::json_pointer("/rules/chip/score")},
        {"chip_threshold",Json::json_pointer("/rules/chip/threshold")}
    };
    CsvFile out(path.parent_path());
    const int evidenceIndex=sqlite3_column_count(q)-(cycles || rework?0:1);
    int algorithmIndex=-1;
    std::string header="\xef\xbb\xbf";
    if(performance) header+=performanceHeader;
    else for(int i=0;i<evidenceIndex;++i) {
        if(i) header+=',';
        const char* column=sqlite3_column_name(q,i);
        if(std::strcmp(column,"algorithm")==0) algorithmIndex=i;
        header+=column;
    }
    if(type==Report::Inspections) for(auto& field:fields) {
        header+=',';
        header+=field.name;
    }
    out.write(header);
    int64_t rows=0;
    for(;;) {
        int code=sqlite3_step(q);
        if(code==SQLITE_DONE) break;
        if(code!=SQLITE_ROW) check(db,code);
        if(performance) {
            out.write(performanceRow(q));
            ++rows;
            continue;
        }
        std::string line;
        for(int i=0;i<evidenceIndex;++i) appendCsv(line,columnValue(q,i));
        if(type==Report::Inspections) {
            const auto evidence=Json::parse(columnValue(q,evidenceIndex).get<std::string>());
            const bool rules=algorithmIndex>=0 && columnValue(q,algorithmIndex)=="rules";
            for(const auto& field:fields) {
                if(rules && std::strcmp(field.name,"backend")==0) appendCsv(line,"opencv-cpu");
                else if(evidence.contains(field.key)) appendCsv(line,evidence.at(field.key));
                else line+=',';
            }
        }
        out.write(line);
        ++rows;
    }
    out.publish(path);
    return {{"path",path.string()},{"rows",rows},{"exported_ms",exported},{"scope",rework?"rework":performance?"performance":cycles?"cycles":"inspections"},
            {"filter",{{"begin",f.begin},{"end",f.end},{"id",f.id},{"part",f.part},
                       {"result",f.result},{"version",f.version}}}};
}
} // namespace iv
