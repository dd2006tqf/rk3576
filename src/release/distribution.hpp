#pragma once
#include "common/config.hpp"
#include <QLockFile>

namespace iv::deployment {
std::string identifier(const std::string& id);
std::string digest(const std::string& value);
void directory(const fs::path& path);
void syncFile(const fs::path& path);
void publish(const fs::path& stage,const fs::path& dest);
void linkTo(const fs::path& link,const fs::path& relative);
void expectLink(const fs::path& link,const fs::path& relative);
void save(const fs::path& path,const Json& data);
Json inspectPackage(const fs::path& root,const std::string& pin,bool installed);
void attachData(const fs::path& root);

class Lock {
    QLockFile file;
public:
    explicit Lock(const fs::path& path);
};

struct Layout {
    fs::path home;
    void prepare() const;
    fs::path version(const std::string& id) const;
    fs::path settings(const Json& state) const;
    fs::path store(const Json& state) const;
    Json active() const;
    std::string pin(const std::string& id) const;
    Json candidate(const std::string& id) const;
    void record(const Json& event) const;
};
Json entry(std::string action,std::string actor,std::string reason);
void finish(const Layout& site,Json& event,std::string error={});
}
