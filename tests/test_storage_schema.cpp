#include "schema.hpp"
#include <sqlite3.h>
#include <iostream>
#include <string>

namespace {

int failures = 0;

#define CHECK(cond)                                                                 \
    do {                                                                            \
        if (!(cond)) {                                                              \
            std::cerr << __FILE__ << ":" << __LINE__ << " CHECK failed: " #cond "\n"; \
            ++failures;                                                             \
        }                                                                           \
    } while (0)

int exec(sqlite3* db, const std::string& sql) {
    return sqlite3_exec(db, sql.c_str(), nullptr, nullptr, nullptr);
}

void expectFail(sqlite3* db, const std::string& sql, const std::string& needle) {
    char* err = nullptr;
    const int rc = sqlite3_exec(db, sql.c_str(), nullptr, nullptr, &err);
    const std::string msg = err ? err : "";
    if (err) sqlite3_free(err);
    if (rc == SQLITE_OK) {
        std::cerr << "expected failure but succeeded: " << sql << "\n";
        ++failures;
        return;
    }
    if (msg.find(needle) == std::string::npos) {
        std::cerr << "expected error containing \"" << needle << "\", got: " << msg << "\n";
        ++failures;
    }
}

}  // namespace

int main() {
    sqlite3* db = nullptr;
    CHECK(sqlite3_open(":memory:", &db) == SQLITE_OK);
    CHECK(exec(db, "PRAGMA foreign_keys=ON") == SQLITE_OK);
    CHECK(exec(db, iv::schemaV1) == SQLITE_OK);
    CHECK(exec(db, iv::schemaV2) == SQLITE_OK);
    CHECK(exec(db, iv::schemaV3) == SQLITE_OK);

    const std::string finalId = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
    const std::string pendingId = "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb";

    // 已终判（NG）的检测单
    CHECK(exec(db,
               "INSERT INTO inspections(inspection_id,part_id,session_id,frame_id,captured_ms,finished_ms,"
               "recipe_version,recipe_json,model_hash,algorithm,evidence_json,threshold,score,result,reason,"
               "image_state,has_overlay) VALUES('" + finalId +
                   "','P001','s1',1,1000,2000,'PIXEL-2','{}','hash','rules','{\"rules\":{}}',0.5,1.0,"
                   "'NG','疑似磕碰','READY',0)") == SQLITE_OK);

    // 未终判（PENDING）的检测单，用于验证复核必须在终判后
    CHECK(exec(db,
               "INSERT INTO inspections(inspection_id,part_id,session_id,frame_id,captured_ms,finished_ms,"
               "recipe_version,recipe_json,model_hash,algorithm,evidence_json,threshold,score,result,reason,"
               "image_state,has_overlay) VALUES('" + pendingId +
                   "','P002','s2',2,3000,NULL,'PIXEL-2','{}','hash','rules','{}',NULL,NULL,"
                   "'PENDING','','WRITING',0)") == SQLITE_OK);

    // 终判后，判定相关字段不可改
    expectFail(db, "UPDATE inspections SET result='OK' WHERE inspection_id='" + finalId + "'",
               "final inspection is immutable");
    expectFail(db, "UPDATE inspections SET score=2.0 WHERE inspection_id='" + finalId + "'",
               "final inspection is immutable");
    expectFail(db, "UPDATE inspections SET threshold=2.0 WHERE inspection_id='" + finalId + "'",
               "final inspection is immutable");
    expectFail(db, "UPDATE inspections SET reason='改判' WHERE inspection_id='" + finalId + "'",
               "final inspection is immutable");
    expectFail(db, "UPDATE inspections SET evidence_json='{\"x\":1}' WHERE inspection_id='" + finalId + "'",
               "final inspection is immutable");
    expectFail(db, "UPDATE inspections SET part_id='P999' WHERE inspection_id='" + finalId + "'",
               "final inspection is immutable");

    // 非判定字段（叠图标志/图片状态）仍允许运维更新
    CHECK(exec(db, "UPDATE inspections SET has_overlay=1 WHERE inspection_id='" + finalId + "'") == SQLITE_OK);

    // 复核只允许追加：可插入、不可改、不可删
    CHECK(exec(db,
               "INSERT INTO reviews(inspection_id,reviewed_ms,reviewer,decision,reason) VALUES('" + finalId +
                   "',3000,'tester','OK','人工复核')") == SQLITE_OK);
    expectFail(db, "UPDATE reviews SET reason='changed' WHERE review_id=1", "append reviews only");
    expectFail(db, "DELETE FROM reviews WHERE review_id=1", "append reviews only");

    // 未终判的检测单不允许复核
    expectFail(db,
               "INSERT INTO reviews(inspection_id,reviewed_ms,reviewer,decision,reason) VALUES('" + pendingId +
                   "',3000,'tester','OK','人工复核')",
               "inspection not finished");

    sqlite3_close(db);
    if (failures) {
        std::cerr << failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "storage schema trigger tests passed\n";
    return 0;
}
