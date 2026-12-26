#include "common/files.hpp"
#include "common/config.hpp"
#include "storage/internal.hpp"
#include "schema.hpp"
#include <opencv2/imgcodecs.hpp>
#include <cmath>
#include <set>

namespace iv {
namespace store_detail {
void check(sqlite3* db,int code) {
    if(code!=SQLITE_OK) throw std::runtime_error(std::string("SQLite ")+(db?sqlite3_errmsg(db):sqlite3_errstr(code)));
}

void bindValues(sqlite3* db,sqlite3_stmt* q,const Json& values) {
    int k=0;
    for(auto& v:values) {
        ++k;
        if(v.is_null()) check(db,sqlite3_bind_null(q,k));
        else if(v.is_number_integer()) check(db,sqlite3_bind_int64(q,k,v.get<int64_t>()));
        else if(v.is_boolean()) check(db,sqlite3_bind_int(q,k,v.get<bool>()));
        else if(v.is_number_float()) check(db,sqlite3_bind_double(q,k,v.get<double>()));
        else {
            auto& s=v.get_ref<const std::string&>();
            check(db,sqlite3_bind_text(q,k,s.data(),int(s.size()),SQLITE_TRANSIENT));
        }
    }
}

// CSV 和归档校验按字节数读取文本，保留内嵌的空字符。
Json columnValue(sqlite3_stmt* q,int i) {
    switch(sqlite3_column_type(q,i)) {
    case SQLITE_INTEGER: return sqlite3_column_int64(q,i);
    case SQLITE_FLOAT: return sqlite3_column_double(q,i);
    case SQLITE_TEXT: {
        const auto* data=reinterpret_cast<const char*>(sqlite3_column_text(q,i));
        if(!data) throw std::bad_alloc();
        return std::string(data,sqlite3_column_bytes(q,i));
    }
    default: return nullptr;
    }
}

void backup(sqlite3* source,const fs::path& path) {
    sqlite3* out=nullptr;
    int rc=sqlite3_open(path.c_str(),&out);
    std::unique_ptr<sqlite3,decltype(&::sqlite3_close)> dest(out,sqlite3_close);
    check(out,rc);
    auto task=sqlite3_backup_init(out,"main",source,"main");
    if(!task) throw std::runtime_error(sqlite3_errmsg(out));
    int result=sqlite3_backup_step(task,-1);
    check(out,sqlite3_backup_finish(task));
    if(result!=SQLITE_DONE) throw std::runtime_error("数据库迁移前备份未完成");
}

void validId(const std::string& id) {
    if(id.size()!=32 || id.find_first_not_of("0123456789abcdef")!=std::string::npos)
        throw std::runtime_error("无效检测编号");
}
} // namespace store_detail

using namespace store_detail;
namespace {
bool ready(const fs::path& file) {
    return fs::is_regular_file(file) && !cv::imread(file.string(),cv::IMREAD_UNCHANGED).empty();
}
} // namespace

void Store::exec(const std::string& sql){ check(db,sqlite3_exec(db,sql.c_str(),nullptr,nullptr,nullptr)); }

Json Store::query(const std::string& sql,const Json& values) {
    sqlite3_stmt* q=nullptr;
    check(db,sqlite3_prepare_v2(db,sql.c_str(),-1,&q,nullptr));
    std::unique_ptr<sqlite3_stmt,decltype(&::sqlite3_finalize)> statement(q,sqlite3_finalize);
    if(!values.is_array() || values.size()!=size_t(sqlite3_bind_parameter_count(q)))
        throw std::logic_error("SQL 参数数量错误");
    bindValues(db,q,values);
    Json rows=Json::array();
    for(;;) {
        int code=sqlite3_step(q);
        if(code==SQLITE_DONE) break;
        if(code!=SQLITE_ROW) check(db,code);
        Json row=Json::object();
        for(int i=0;i<sqlite3_column_count(q);++i) {
            auto key=sqlite3_column_name(q,i);
            switch(sqlite3_column_type(q,i)) {
            case SQLITE_INTEGER:row[key]=sqlite3_column_int64(q,i);break;
            case SQLITE_FLOAT:row[key]=sqlite3_column_double(q,i);break;
            case SQLITE_TEXT:row[key]=reinterpret_cast<const char*>(sqlite3_column_text(q,i));break;
            default:row[key]=nullptr;
            }
        }
        rows.push_back(std::move(row));
    }
    return rows;
}

Store::Store(const Json& config,bool reader):root(runtime(config)),storage(config.at("storage")) {
    loadSqlite();
    if(!reader && fs::exists(root/".iv-replay.json")!=config.contains("replay_input"))
        throw std::runtime_error("回放库与现场库不能混用");
    if(!reader) fs::create_directories(root/"images");
    try {
        int rc=sqlite3_open_v2((root/"station.db").c_str(),&db,
             reader?SQLITE_OPEN_READONLY:(SQLITE_OPEN_READWRITE|SQLITE_OPEN_CREATE),nullptr);
        check(db,rc);
        exec("PRAGMA foreign_keys=ON; PRAGMA busy_timeout=3000");
        if(reader) return;
        int version=query("PRAGMA user_version").at(0).at("user_version").get<int>();
        if(version<0 || version>3) throw std::runtime_error("不支持此数据库版本");
        if(version==1 || version==2) backup(db,root/("before-v3-"+uid()+".db"));
        if(version==0) exec(schemaV1);
        if(version<2) exec(schemaV2);
        if(version<3) exec(schemaV3);
        exec("PRAGMA journal_mode=WAL; PRAGMA synchronous=FULL");
    } catch(...) {
        sqlite3_close(db);
        db=nullptr;
        throw;
    }
}
Store::~Store(){sqlite3_close(db);}

void Store::purge(const std::string& id) {
    validId(id);
    auto dir=root/"images"/id;
    fs::remove_all(dir);
    syncDir(dir.parent_path());
    query("UPDATE inspections SET image_state='PURGED',has_overlay=0 WHERE inspection_id=? AND image_state='PURGING'",{id});
}

void Store::maintain() {
    auto limit=utcMs()-86400000LL*storage.at("ok_retention_days").get<int>();
    for(auto& r:query(R"(SELECT inspection_id FROM inspections i WHERE result='OK' AND captured_ms<?
          AND image_state='READY' AND NOT EXISTS (SELECT 1 FROM reviews r WHERE r.inspection_id=i.inspection_id)
          ORDER BY captured_ms LIMIT 100)",{limit})) {
        std::string id=r.at("inspection_id");
        query("UPDATE inspections SET image_state='PURGING' WHERE inspection_id=? AND image_state='READY'",{id});
        if(sqlite3_changes(db)==1) purge(id);
    }
    if(fs::space(root).available/1048576<storage.at("min_free_mib").get<uint64_t>())
        throw std::runtime_error("磁盘剩余空间低于工位下限，暂停接件");
}

std::vector<std::string> Store::recover() {
    std::vector<std::string> unfinished;
    if(query("PRAGMA quick_check").at(0).at("quick_check")!="ok") throw std::runtime_error("数据库损坏");
    reconcileEvents();
    query(R"(UPDATE cycle_timings SET output_valid=0,reason='工位中断，尚未建单'
             WHERE inspection_id IS NULL AND reason IS NULL)");
    std::set<std::string> known;
    for(auto& item:query("SELECT inspection_id,image_state,has_overlay FROM inspections WHERE image_state<>'PURGED'")) {
        std::string id=item["inspection_id"];
        validId(id);
        auto state=item["image_state"];
        if(state=="PURGING") {purge(id);continue;}
        known.insert(id);
        auto dir=root/"images"/id;
        if(state=="WRITING") {
            unfinished.push_back(id);
            bool raw=ready(dir/"raw.png");
            query(R"(UPDATE inspections SET result='ERROR',reason='上次检测中断',finished_ms=?,image_state=?
                   WHERE inspection_id=? AND result='PENDING')",{utcMs(),raw?"READY":"MISSING",id});
            query("UPDATE cycle_timings SET output_valid=0,reason='上次检测中断' WHERE inspection_id=?",{id});
        } else if(state=="READY") {
            // 逐件读取证据，避免把整库元数据一次性载入内存。旧库以原图和叠图标志为准。
            const auto row=query("SELECT evidence_json FROM inspections WHERE inspection_id=?",{id});
            const auto evidence=Json::parse(row.at(0).at("evidence_json").get_ref<const std::string&>());
            const auto hashes=evidence.value("sha256",Json::object());
            const bool directory=fs::is_directory(fs::symlink_status(dir));
            auto missing=Json::array();
            for(const std::string name:{"raw.png","overlay.png","aligned.png","pose.png","difference.png",
                                        "map.f32","rules_map.f32"}) {
                if(name!="raw.png" && !(name=="overlay.png" && item["has_overlay"]==1) &&
                   !hashes.contains(name)) continue;
                if(!directory || !fs::is_regular_file(fs::symlink_status(dir/name))) missing.push_back(name);
            }
            if(missing.empty()) continue;
            log({{"device","storage"},{"code","MISSING"},{"inspection_id",id},{"files",missing}});
        }
    }
    auto quarantine=[&](const fs::path& path) {
        fs::create_directories(root/"quarantine");
        fs::rename(path,root/"quarantine"/(uid()+"-"+path.filename().string()));
    };
    for(auto& entry:fs::directory_iterator(root/"images")) {
        if(entry.is_symlink() || !entry.is_directory() || !known.count(entry.path().filename().string())) {
            quarantine(entry.path());continue;
        }
        for(auto& file:fs::directory_iterator(entry.path())) if(file.path().extension()==".tmp") quarantine(file.path());
    }
    maintain();
    return unfinished;
}

void Store::reserve(const Ticket& t) {
    validId(t.id);
    if(fs::space(root).available/1048576<storage.at("min_free_mib").get<uint64_t>())
        throw std::runtime_error("存储空间不足，无法建单");
    const Frame& f=*t.frame;
    auto recipe=t.config;
    recipe["readback"]=f.metadata;
    recipe["cycle"]=t.cycle;
    recipe["run_id"]=t.run;
    recipe["devices"]=t.device;
    auto d=t.device;
    Transaction tr(db);
    query(R"(INSERT INTO inspections(inspection_id,part_id,session_id,frame_id,captured_ms,
          recipe_version,recipe_json,model_hash,algorithm) VALUES(?,NULLIF(?,''),?,?,?,?,?,?,?))",
          {t.id,t.part,f.session,f.seq,f.utc,recipe.at("version"),recipe.dump(),t.hash,recipe.at("mode")});
    query(R"(UPDATE cycle_timings SET inspection_id=?,lock_us=?,lux=?,lux_age_ms=?
          WHERE run_id=? AND cycle=? AND inspection_id IS NULL AND reason IS NULL)",
          {t.id,t.lockUs,d["lux"],d["lux_age_ms"],t.run,t.cycle});
    if(sqlite3_changes(db)!=1) throw std::runtime_error("无法关联接件周期，已中止建单");
    query(R"(INSERT INTO device_snapshots(inspection_id,profile,io_session,di_sample_ms,di_age_ms,di_mask,ro_mask,
          lux,lux_sample_ms,lux_age_ms,lux_status,trigger_kind) VALUES(?,?,?,?,?,?,?,?,?,?,?,?))",
          {t.id,recipe.at("profile"),d["io_session"],d["di_sample_ms"],d["di_age_ms"],d["di_mask"],
           d["ro_mask"],d["lux"],d["lux_sample_ms"],d["lux_age_ms"],d.at("lux_status"),t.trigger});
    tr.commit();
    auto dir=root/"images"/t.id;
    if(!fs::create_directory(dir)) throw std::runtime_error("原图目录冲突");
    syncDir(dir.parent_path());
    writePng(dir/"raw.png",f.bgr);
}

Decision Store::finish(const std::string& id,Result& r,const std::function<void(Result&)>& beforeCommit) {
    validId(id);
    auto dir=root/"images"/id;
    Json& evidence=r.evidence;
    try {
        if(r.decision==Decision::None || (r.score&&!std::isfinite(*r.score)) ||
           (r.threshold&&!std::isfinite(*r.threshold))) throw std::runtime_error("判定或分数无效");
        auto remember=[&](const std::string& key) {evidence["sha256"][key]=fileHash(dir/key);};
        remember("raw.png");
        auto image=[&](const char* file,const cv::Mat& mat){
            if(!mat.empty()){writePng(dir/file,mat);remember(file);}
        };
        image("aligned.png",r.aligned);
        image("pose.png",r.pose);
        image("overlay.png",r.overlay);
        image("difference.png",r.difference);
        auto heat=[&](const char* file,const cv::Mat& map) {
            if(map.empty()) return;
            auto m=map.isContinuous()?map:map.clone();
            if(m.type()!=CV_32FC1||!cv::checkRange(m)) throw std::runtime_error("异常热图无效");
            writeAtomic(dir/file,std::string(reinterpret_cast<const char*>(m.data),m.total()*sizeof(float)));
            evidence["map_shape"]={m.rows,m.cols};
            remember(file);
        };
        heat("map.f32",r.heatmap);
        heat("rules_map.f32",r.rulesHeatmap);
        Transaction tr(db);
        // 在昂贵的图片写入之后，终态写入之前，再判定本件的有效性。
        beforeCommit(r);
        query(R"(UPDATE inspections SET result=?,reason=?,score=?,threshold=?,evidence_json=?,finished_ms=?,
               image_state='READY',has_overlay=? WHERE inspection_id=? AND result='PENDING')",
              {name(r.decision),r.reason,r.score?Json(*r.score):Json(nullptr),r.threshold?Json(*r.threshold):Json(nullptr),
               evidence.dump(),utcMs(),!r.overlay.empty(),id});
        if(sqlite3_changes(db)!=1) throw std::runtime_error("未找到待提交记录");
        tr.commit();
        return r.decision;
    } catch(const std::exception& e) {
        auto rows=query("SELECT result FROM inspections WHERE inspection_id=?",{id});
        if(rows.empty()) throw;
        auto d=rows.front().at("result");
        if(d==name(r.decision) && r.decision!=Decision::None) return r.decision;
        if(d=="PENDING") {
            query(R"(UPDATE inspections SET result='ERROR',reason=?,finished_ms=?,image_state=?
                    WHERE inspection_id=? AND result='PENDING')",
                  {e.what(),utcMs(),ready(dir/"raw.png")?"READY":"MISSING",id});
        }
        throw;
    }
}
} // namespace iv
