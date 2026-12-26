#include "storage/internal.hpp"
#include <algorithm>

namespace iv {
namespace store_detail {
const std::string where=R"( WHERE i.result!='PENDING' AND i.captured_ms>=?1 AND i.captured_ms<?2
 AND (?3='' OR i.result=?3) AND (?4='' OR instr(i.inspection_id,?4)>0)
 AND (?5='' OR i.part_id=?5) AND (?6='' OR i.recipe_version=?6) )";
const std::string cyclesFrom=R"( FROM cycle_timings c LEFT JOIN inspections i ON i.inspection_id=c.inspection_id
 WHERE c.started_ms>=?1 AND c.started_ms<?2 AND (?3='' OR i.result=?3)
 AND (?4='' OR instr(c.inspection_id,?4)>0) AND (?5='' OR i.part_id=?5)
 AND (?6='' OR c.recipe_version=?6) )";
const std::string latest=R"( FROM inspections i LEFT JOIN reviews r ON r.review_id=
 (SELECT max(review_id) FROM reviews WHERE inspection_id=i.inspection_id) )";
// 区间内首次检测作基数。同一实物号的后续检测计为复检，不推断实际维修情况。
const std::string reworkByPart=R"(SELECT i.part_id,count(*) AS inspections,count(*)-1 AS repeat_count,
    min(i.captured_ms) AS first_ms,max(i.captured_ms) AS latest_ms,
    count(*) FILTER(WHERE i.result='OK') AS ok_count,count(*) FILTER(WHERE i.result='NG') AS ng_count,
    count(*) FILTER(WHERE i.result='REVIEW') AS review_count,count(*) FILTER(WHERE i.result='ERROR') AS error_count
    FROM inspections i)"+where+" AND trim(i.part_id)<>'' GROUP BY i.part_id HAVING count(*)>1 ";
Json args(const Filter& f){return Json::array({f.begin,f.end,f.result,f.id,f.part,f.version});}
} // namespace store_detail

using namespace store_detail;

Json Store::history(const Filter& f) {
    auto a=args(f);
    a.push_back(int64_t(std::max(0,f.page))*30);
    return query(R"(SELECT i.inspection_id,i.part_id,i.recipe_version,i.captured_ms,i.result,i.reason,i.image_state,
          coalesce(r.review_id,0) AS last_review_id,r.decision AS review_decision)"+latest+where+
          "ORDER BY i.captured_ms DESC,i.inspection_id DESC LIMIT 30 OFFSET ?7",a);
}

Json Store::receipt(const std::string& id) {
    validId(id);
    auto rows=query("SELECT result,reason,score FROM inspections WHERE inspection_id=? AND result!='PENDING'",{id});
    return rows.empty()?Json(nullptr):rows.front();
}

Json Store::detail(const std::string& id) {
    validId(id);
    auto rows=query("SELECT * FROM inspections WHERE inspection_id=?",{id});
    if(rows.empty()) throw std::runtime_error("找不到检测编号");
    auto r=rows.front();
    r["image_dir"]=(root/"images"/id).string();
    auto d=query("SELECT * FROM device_snapshots WHERE inspection_id=?",{id});
    r["device"]=d.empty()?Json::object():d.front();
    auto timing=query("SELECT * FROM cycle_timings WHERE inspection_id=?",{id});
    r["timing"]=timing.empty()?Json::object():timing.front();
    r["events"]=query("SELECT * FROM device_events WHERE inspection_id=? ORDER BY event_id DESC",{id});
    auto reviews=query("SELECT * FROM reviews WHERE inspection_id=? ORDER BY review_id DESC",{id});
    r["last_review_id"]=reviews.empty()?Json(0):reviews.front().at("review_id");
    r["reviews"]=std::move(reviews);
    return r;
}

void Store::review(const std::string& id,int64_t lastReview,const std::string& reviewer,
                   const std::string& decision,const std::string& reason) {
    Transaction tr(db);
    query(R"(INSERT INTO reviews(inspection_id,reviewed_ms,reviewer,decision,reason)
          SELECT inspection_id,?,?,?,? FROM inspections WHERE inspection_id=? AND result<>'PENDING'
          AND (SELECT coalesce(max(review_id),0) FROM reviews WHERE inspection_id=inspections.inspection_id)=?)",
          {utcMs(),reviewer,decision,reason,id,lastReview});
    if(sqlite3_changes(db)!=1) throw std::runtime_error("记录已更新，请重新查询后再提交");
    tr.commit();
}

Json Store::statistics(const Filter& f) {
    auto a=args(f);
    // 同一个读事务固定统计分母与时延样本。只保存各件耗时，避免把整班证据载入内存。
    exec("BEGIN");
    Json result;
    std::vector<int64_t> samples;
    Json trend=Json::array();
    try {
        result=query(R"(SELECT count(*) AS total,count(*) FILTER(WHERE i.result='OK') AS OK,
             count(*) FILTER(WHERE i.result='NG') AS NG,count(*) FILTER(WHERE i.result='REVIEW') AS REVIEW,
             count(*) FILTER(WHERE i.result='ERROR') AS ERROR,count(*) FILTER(WHERE r.decision<>i.result) AS changed)"
             +latest+where,a).at(0);
        result["rework"]=query("SELECT count(*) AS parts,coalesce(sum(repeat_count),0) AS repeats FROM ("+
                               reworkByPart+")",a).at(0);
        result["cycles"]=query(R"(SELECT count(*) AS total,
            count(*) FILTER(WHERE c.inspection_id IS NULL AND c.reason IS NOT NULL) AS cancelled,
            count(*) FILTER(WHERE i.result='PENDING' OR (c.inspection_id IS NULL AND c.reason IS NULL)) AS pending,
            count(*) FILTER(WHERE i.result='ERROR') AS failed,
            count(*) FILTER(WHERE i.result='REVIEW') AS review,
            count(*) FILTER(WHERE i.result IN ('OK','NG')) AS decided,
            count(*) FILTER(WHERE i.result IN ('OK','NG') AND c.output_valid=0) AS suppressed)"
            +cyclesFrom,a).at(0);
        // 各阶段独立计算最近秩百分位，空值不参加排序，也不补成 0。
        result["latency"]=query(R"(WITH accepted AS (
            SELECT c.di_us,c.lock_us,c.commit_us,c.ro_readback_us,c.ui_us)" +cyclesFrom+
            R"(AND i.result IN ('OK','NG')
        ), stages(stage,us) AS (
            SELECT 0,lock_us-di_us FROM accepted UNION ALL
            SELECT 1,commit_us-lock_us FROM accepted UNION ALL
            SELECT 2,ro_readback_us-commit_us FROM accepted UNION ALL
            SELECT 3,ui_us-commit_us FROM accepted
        ), ranked AS (
            SELECT stage,us,row_number() OVER(PARTITION BY stage ORDER BY us IS NULL,us) AS pos,
                   count(us) OVER(PARTITION BY stage) AS n FROM stages
        ) SELECT stage,count(us) AS measured,count(*)-count(us) AS missing,
                 max(us) FILTER(WHERE pos=(n+1)/2) AS p50_us,
                 max(us) FILTER(WHERE pos=(95*n+99)/100) AS p95_us,
                 max(us) FILTER(WHERE pos=(99*n+99)/100) AS p99_us,max(us) AS max_us
            FROM ranked GROUP BY stage ORDER BY stage)",a);
        int64_t timedOut=0,first=0,late=0,tracked=0;
        const auto sql=R"(SELECT i.captured_ms,e.details_json FROM inspections i JOIN device_events e
                  ON e.event_id=(SELECT max(event_id) FROM device_events
                         WHERE inspection_id=i.inspection_id AND event_code='COMMITTED'))"+where+
                  " ORDER BY i.captured_ms DESC,i.inspection_id DESC";
        sqlite3_stmt* q=nullptr;
        check(db,sqlite3_prepare_v2(db,sql.c_str(),-1,&q,nullptr));
        std::unique_ptr<sqlite3_stmt,decltype(&::sqlite3_finalize)> statement(q,sqlite3_finalize);
        bindValues(db,q,a);
        for(;;) {
            int rc=sqlite3_step(q);
            if(rc==SQLITE_DONE) break;
            if(rc!=SQLITE_ROW) check(db,rc);
            auto data=reinterpret_cast<const char*>(sqlite3_column_text(q,1));
            if(!data) continue;
            const auto log=Json::parse(data,nullptr,false);
            if(!log.contains("elapsed_ms") || !log.at("elapsed_ms").is_number_integer()) continue;
            int64_t ms=log.at("elapsed_ms");
            if(ms<0) continue;
            if(log.contains("timed_out")) {
                ++tracked;
                if(log.value("timed_out",false)) ++timedOut;
                if(log.value("first_after_load",false)) ++first;
                if(log.value("late_commit",false)) ++late;
            }
            samples.push_back(ms);
            if(trend.size()<100)
                trend.push_back({{"captured_ms",sqlite3_column_int64(q,0)},{"elapsed_ms",ms}});
        }
        result["commits"]={{"tracked",tracked},{"timed_out",timedOut},{"first_after_load",first},{"late",late}};
        exec("COMMIT");
    } catch(...) {
        sqlite3_exec(db,"ROLLBACK",nullptr,nullptr,nullptr);
        throw;
    }
    result["missing"]=result.at("total").get<int64_t>()-static_cast<int64_t>(samples.size());
    for(size_t rank:{50,95,99}) {
        auto key="p"+std::to_string(rank)+"_ms";
        result[key]=nullptr;
        if(samples.empty()) continue;
        auto pos=samples.begin()+((rank*samples.size()-1)/100);
        std::nth_element(samples.begin(),pos,samples.end());
        result[key]=*pos;
    }
    result["trend"]=std::move(trend);
    return result;
}

Json Store::events(){return query("SELECT * FROM device_events ORDER BY event_id DESC LIMIT 200");}

namespace {
Json median(std::vector<int64_t>& values) {
    if(values.empty()) return nullptr;
    std::sort(values.begin(),values.end());
    return (double(values[(values.size()-1)/2])+values[values.size()/2])/2.;
}

Json resourceRow(const Json& event,const Json& previous) {
    const auto& m=event.at("metrics");
    const auto& s=event.at("status");
    Json row={{"utc_ms",event.at("utc_ms")},{"version",event.at("version")},
              {"sample_mono_us",m.at("sample_mono_us")},{"cpu_us",m.at("cpu_us")},
              {"cpu_percent",nullptr},{"committed",s.at("committed")},{"late_commits",s.at("late_commits")}};
    for(auto key:{"rss_kib","peak_rss_kib","fd_count","threads","temperature_c","free_bytes"}) row[key]=m.at(key);
    for(auto key:{"reader","writer","inference"}) row[key]=s.at(key);
    if(!previous.empty() && row.at("cpu_us").is_number_integer() && previous.at("cpu_us").is_number_integer()) {
        auto dt=row.at("sample_mono_us").get<int64_t>()-previous.at("sample_mono_us").get<int64_t>();
        auto cpu=row.at("cpu_us").get<int64_t>()-previous.at("cpu_us").get<int64_t>();
        if(dt>0 && cpu>=0) row["cpu_percent"]=100.*cpu/dt;
    }
    return row;
}
}

Json Store::processHistory(const std::string& run) {
    // 单调时钟只能在同一次运行内相减。首尾各半小时只使用非重叠窗口。
    auto rows=query(R"(SELECT details_json FROM device_events WHERE device='process'
        AND event_code='RESOURCES' AND session_id=? ORDER BY event_id DESC LIMIT 1441)",{run});
    const bool truncated=rows.size()>1440;
    if(truncated) rows.erase(rows.end()-1);
    Json samples=Json::array();
    for(auto it=rows.rbegin();it!=rows.rend();++it) {
        auto e=Json::parse(it->at("details_json").get_ref<const std::string&>());
        samples.push_back(resourceRow(e,samples.empty()?Json(nullptr):samples.back()));
    }
    Json result={{"run_id",run},{"truncated",truncated},{"cpu_per_core",true},{"rss_windows",nullptr}};
    constexpr int64_t halfHour=1800LL*1000000;
    if(samples.size()>=2) {
        auto begin=samples.front().at("sample_mono_us").get<int64_t>();
        auto end=samples.back().at("sample_mono_us").get<int64_t>();
        result["sample_span_ms"]=(end-begin)/1000;
        if(end-begin>=2*halfHour) {
            std::vector<int64_t> first,last;
            for(const auto& item:samples) {
                if(!item.at("rss_kib").is_number_integer()) continue;
                auto t=item.at("sample_mono_us").get<int64_t>();
                if(t<begin+halfHour) first.push_back(item.at("rss_kib").get<int64_t>());
                if(t>end-halfHour) last.push_back(item.at("rss_kib").get<int64_t>());
            }
            result["rss_windows"]={{"first_kib",median(first)},{"last_kib",median(last)},
                                   {"first_n",first.size()},{"last_n",last.size()}};
        }
    }
    result["samples"]=std::move(samples);
    // 允许跨进程显示故障，按 run_id 与 clip_id 配对。重启后也能查到最后一段现场。
    Json clips=Json::array();
    auto faults=query(R"(SELECT details_json FROM device_events WHERE device='station'
       AND event_code IN ('FAULT','FAULT_FOLLOWUP') ORDER BY event_id DESC LIMIT 32)");
    for(auto& item:faults) {
        auto event=Json::parse(item.at("details_json").get_ref<const std::string&>());
        if(event.contains("clip_id")) clips.push_back(std::move(event));
    }
    result["faults"]=std::move(clips);
    return result;
}
} // namespace iv
