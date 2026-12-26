#pragma once
#include "storage/store.hpp"
#include "storage/sqlite_api.hpp"

namespace iv::store_detail {
void check(sqlite3* db,int code);
void bindValues(sqlite3* db,sqlite3_stmt* q,const Json& values);
Json columnValue(sqlite3_stmt* q,int i);
void backup(sqlite3* source,const fs::path& path);
void validId(const std::string& id);

struct Transaction {
    sqlite3* db;
    bool open=true;
    explicit Transaction(sqlite3* d):db(d){check(db,sqlite3_exec(db,"BEGIN IMMEDIATE",nullptr,nullptr,nullptr));}
    void commit(){check(db,sqlite3_exec(db,"COMMIT",nullptr,nullptr,nullptr));open=false;}
    ~Transaction(){if(open)sqlite3_exec(db,"ROLLBACK",nullptr,nullptr,nullptr);}
};

// 历史、统计和 CSV 共用同一组筛选条件和参数顺序。
extern const std::string where,cyclesFrom,latest,reworkByPart;
Json args(const Filter& f);
} // namespace iv::store_detail
