#include "common/files.hpp"
#include "storage/internal.hpp"
#include "vision/background/desk_profiles.hpp"
#include "common/hash.hpp"
#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <fcntl.h>
#include <system_error>
#include <unistd.h>

namespace iv {
using namespace store_detail;
namespace {
// 仅预检副本需要逐表对账。按主键逐行编码，换行分隔的 JSON 数组保留空值、数字和文本的区别。
Json tableEvidence(sqlite3* db,const std::string& sql) {
    sqlite3_stmt* q=nullptr;
    check(db,sqlite3_prepare_v2(db,sql.c_str(),-1,&q,nullptr));
    std::unique_ptr<sqlite3_stmt,decltype(&::sqlite3_finalize)> statement(q,sqlite3_finalize);
    QCryptographicHash digest(QCryptographicHash::Sha256);
    int64_t count=0;
    for(;;) {
        const auto rc=sqlite3_step(q);
        if(rc==SQLITE_DONE) break;
        if(rc!=SQLITE_ROW) throw std::runtime_error(sqlite3_errmsg(db));
        auto row=Json::array();
        for(int i=0;i<sqlite3_column_count(q);++i) {
            if(sqlite3_column_type(q,i)==SQLITE_BLOB)
                throw std::runtime_error("业务表包含不支持的二进制字段");
            const auto value=columnValue(q,i);
            if(value.is_number_float() && !std::isfinite(value.get<double>()))
                throw std::runtime_error("业务表包含非有限浮点数");
            row.push_back(value);
        }
        appendHash(digest,row.dump()+"\n");
        ++count;
    }
    return {{"rows",count},{"sha256",digest.result().toHex().toStdString()}};
}
} // namespace

Json Store::schemaHealth(bool includeRecords) {
    const auto version=query("PRAGMA user_version").at(0).at("user_version").get<int>();
    const auto checkRows=query("PRAGMA integrity_check(1)");
    if(checkRows.size()!=1 || checkRows.at(0).at("integrity_check")!="ok")
        throw std::runtime_error("工位库完整性异常，禁止切换");
    if(!query("PRAGMA foreign_key_check").empty())
        throw std::runtime_error("工位库存在无效外键，禁止切换");
    if(version>=1) query("SELECT inspection_id,image_state FROM inspections LIMIT 0");
    if(version>=2) query("SELECT inspection_id FROM device_snapshots LIMIT 0");
    if(version>=3) query("SELECT run_id,cycle,commit_us FROM cycle_timings LIMIT 0");
    Json health={{"user_version",version},{"integrity","ok"},{"foreign_key_errors",0}};
    if(includeRecords) {
        auto tables=Json::object();
        if(version>=1) {
            tables["inspections"]=tableEvidence(db,"SELECT * FROM inspections ORDER BY inspection_id");
            tables["reviews"]=tableEvidence(db,"SELECT * FROM reviews ORDER BY review_id");
        }
        if(version>=2) {
            tables["device_snapshots"]=tableEvidence(db,"SELECT * FROM device_snapshots ORDER BY inspection_id");
            tables["device_events"]=tableEvidence(db,"SELECT * FROM device_events ORDER BY event_id");
        }
        if(version>=3)
            tables["cycle_timings"]=tableEvidence(db,"SELECT * FROM cycle_timings ORDER BY run_id,cycle");
        health["tables"]=std::move(tables);
    }
    return health;
}

namespace {
std::string archiveCopy(const fs::path& source,const fs::path& target) {
    fs::copy_file(source,target);
    int fd=::open(target.c_str(),O_RDONLY|O_CLOEXEC);
    if(fd<0) throw std::system_error(errno,std::generic_category(),"打开备份文件");
    int rc=::fsync(fd),err=errno;
    ::close(fd);
    if(rc<0) throw std::system_error(err,std::generic_category(),"同步备份文件");
    return fileHash(target);
}

// A slot may already point at a different image. Stream the READY records
// without loading the entire evidence history, copying each digest once.
void archiveDesks(sqlite3* db,const fs::path& root,const fs::path& stage,Json& manifest) {
    sqlite3_stmt* q=nullptr;
    const auto sql=R"(SELECT evidence_json FROM inspections WHERE image_state='READY'
                      AND instr(evidence_json,'"desk_slot"')>0)";
    check(db,sqlite3_prepare_v2(db,sql,-1,&q,nullptr));
    std::unique_ptr<sqlite3_stmt,decltype(&::sqlite3_finalize)> statement(q,sqlite3_finalize);
    auto files=Json::object();
    for(;;) {
        const int rc=sqlite3_step(q);
        if(rc==SQLITE_DONE) break;
        if(rc!=SQLITE_ROW) check(db,rc);
        const auto evidence=Json::parse(columnValue(q,0).get<std::string>());
        const auto quality=evidence.find("quality");
        if(quality==evidence.end() || !quality->contains("desk_slot")) continue;
        const std::string slot=quality->at("desk_slot");
        if(slot=="factory") continue;
        const std::string hash=quality->at("desk_sha256");
        if(!deskSlot(slot) || hash.size()!=64 || hash.find_first_not_of("0123456789abcdef")!=std::string::npos)
            throw std::runtime_error("检测背景编号或摘要无效");
        const auto name=hash+".png";
        if(files.contains(name)) continue;
        const auto source=root/"desks"/name;
        if(fs::is_symlink(root/"desks") || fs::is_symlink(source) || !fs::is_regular_file(source))
            throw std::runtime_error("归档缺少检测背景 "+name);
        fs::create_directories(stage/"desks");
        if(archiveCopy(source,stage/"desks"/name)!=hash)
            throw std::runtime_error("归档背景摘要不一致 "+name);
        files[name]=hash;
    }
    if(!files.empty()) {
        syncDir(stage/"desks");
        manifest["desks"]=std::move(files);
    }
}
} // namespace

Json Store::archive(const fs::path& out) {
    if(fs::exists(out) || out.filename().empty()) throw std::invalid_argument("请指定新的备份目录");
    if(!query("SELECT 1 FROM inspections WHERE result='PENDING' OR image_state='PURGING' LIMIT 1").empty())
        throw std::runtime_error("检测或清理尚未完成，请先让工位完成恢复");
    auto stage=out.parent_path()/(out.filename().string()+".pending-"+uid());
    fs::create_directories(stage/"images");
    try {
        backup(db,stage/"station.db");
        Json manifest={{"created_ms",utcMs()},{"database_sha256",fileHash(stage/"station.db")},{"schema",schemaHealth()},
                       {"images",Json::object()},{"missing",Json::array()},{"purged",0}};
        if(fs::is_regular_file(root/".iv-replay.json")) manifest["playback"]=readJson(root/".iv-replay.json");
        auto records=query("SELECT inspection_id,image_state FROM inspections ORDER BY inspection_id");
        for(const auto& item:records) {
            std::string id=item.at("inspection_id");
            validId(id);
            auto dir=root/"images"/id;
            if(item.at("image_state")=="PURGED") {
                manifest["purged"]=manifest.at("purged").get<int64_t>()+1;
                continue;
            }
            if(item.at("image_state")=="MISSING") manifest["missing"].push_back(id);
            if(fs::is_symlink(dir)) throw std::runtime_error("存档图片目录不能为符号链接 "+id);
            if(!fs::is_directory(dir)) {
                if(item.at("image_state")=="MISSING") continue;
                throw std::runtime_error("缺少图片目录 "+id);
            }
            for(const auto& image:fs::directory_iterator(dir)) {
                if(image.is_symlink() || !image.is_regular_file() || image.path().extension()==".tmp") continue;
                auto name=image.path().filename();
                auto target=stage/"images"/id/name;
                fs::create_directories(target.parent_path());
                manifest["images"][id][name.string()]=archiveCopy(image.path(),target);
            }
            if(item.at("image_state")=="READY" && !fs::is_regular_file(stage/"images"/id/"raw.png"))
                throw std::runtime_error("缺少已归档原图 "+id);
            if(fs::is_directory(stage/"images"/id)) syncDir(stage/"images"/id);
        }
        archiveDesks(db,root,stage,manifest);
        manifest["records"]=records.size();
        syncDir(stage/"images");
        writeAtomic(stage/"manifest.json",manifest.dump(2)+"\n");
        if(::renameat2(AT_FDCWD,stage.c_str(),AT_FDCWD,out.c_str(),RENAME_NOREPLACE)<0)
            throw std::system_error(errno,std::generic_category(),"发布备份目录");
        syncDir(out.parent_path());
        return {{"path",out.string()},{"records",records.size()},{"missing",manifest.at("missing").size()}};
    } catch(...) {
        std::error_code ignored;
        fs::remove_all(stage,ignored);
        throw;
    }
}
} // namespace iv
