#pragma once
#include <sqlite3.h>

#ifdef IV_RUNTIME_SQLITE
#include <QLibrary>
#include <mutex>
#include <stdexcept>

// 精简交叉 SDK 可能只有头文件。按声明加载板端 SQLite，所有入口齐备后才允许打开工位库。
namespace iv {
// Store 构造时加载一次，所有存储实现文件共享这些函数指针。
#define IV_SQLITE_API(X) \
    X(sqlite3_backup_init) X(sqlite3_backup_step) X(sqlite3_backup_finish) \
    X(sqlite3_open) X(sqlite3_open_v2) X(sqlite3_close) X(sqlite3_errmsg) X(sqlite3_errstr) \
    X(sqlite3_exec) X(sqlite3_changes) X(sqlite3_prepare_v2) X(sqlite3_step) X(sqlite3_finalize) \
    X(sqlite3_bind_double) X(sqlite3_bind_int) X(sqlite3_bind_int64) X(sqlite3_bind_null) \
    X(sqlite3_bind_text) X(sqlite3_bind_parameter_count) X(sqlite3_column_count) \
    X(sqlite3_column_bytes) X(sqlite3_column_double) X(sqlite3_column_int64) \
    X(sqlite3_column_name) X(sqlite3_column_text) X(sqlite3_column_type)
#define IV_DECLARE(symbol) inline decltype(&::symbol) symbol=nullptr;
IV_SQLITE_API(IV_DECLARE)
#undef IV_DECLARE

inline void loadSqlite() {
    static QLibrary lib(QStringLiteral("libsqlite3.so.0"));
    static std::once_flag init;
    std::call_once(init,[] {
        if(!lib.load()) throw std::runtime_error(lib.errorString().toStdString());
#define IV_RESOLVE(symbol) \
        symbol=reinterpret_cast<decltype(symbol)>(lib.resolve(#symbol)); \
        if(!symbol) throw std::runtime_error("板端 SQLite 缺少 " #symbol);
        IV_SQLITE_API(IV_RESOLVE)
#undef IV_RESOLVE
    });
}
#undef IV_SQLITE_API
} // namespace iv
#else
namespace iv { inline void loadSqlite() {} }
#endif
