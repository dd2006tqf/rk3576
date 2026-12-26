#pragma once
#include "common/types.hpp"
#include "storage/report.hpp"
#include <functional>
#include <deque>
#include <mutex>
struct sqlite3;
namespace iv {
struct Ticket {
    std::string id,part,hash,trigger,run;
    int64_t lockUs=0;
    uint64_t cycle=0;
    std::shared_ptr<const Frame> frame;
    Json device,config;
};
class Store {
public:
    explicit Store(const Json& config,bool reader=false);
    ~Store();
    Store(const Store&)=delete;
    Store& operator=(const Store&)=delete;
    std::vector<std::string> recover();
    Json beginRun(const Json& health,const Json& release);
    Json logStatus() const;
    Json processHistory(const std::string& run);
    Json archive(const fs::path& out);
    Json schemaHealth(bool includeRecords=false);
    void maintain();
    Json receipt(const std::string& id);
    void reserve(const Ticket& ticket);
    Decision finish(const std::string& id,Result& result,const std::function<void(Result&)>& beforeCommit);
    void log(const Json& event);
    void record(Json event);
    void reconcileEvents();
    Json history(const Filter& f);
    Json detail(const std::string& id);
    void review(const std::string& id,int64_t lastReview,const std::string& reviewer,
                const std::string& decision,const std::string& reason);
    Json statistics(const Filter& f);
    Json events();
    Json exportCsv(const Filter& f,const fs::path& path,Report type=Report::Inspections);
private:
    fs::path root;
    Json storage;
    mutable std::mutex logMutex;
    std::string runId,lastLogError;
    uint64_t droppedLines=0;
    std::deque<Json> deferred;
    uint64_t restoredEvents=0,overflowEvents=0;
    size_t deferredCount=0;
    void mirror(const Json& event);
    sqlite3* db=nullptr;
    void exec(const std::string& sql);
    Json query(const std::string& sql,const Json& values=Json::array());
    void purge(const std::string& id);
};
}
