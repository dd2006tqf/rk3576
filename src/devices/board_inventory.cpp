#include "devices/board_inventory.hpp"
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <linux/if.h>
#include <linux/if_arp.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <unistd.h>
#include <cerrno>
#include <fstream>
#include <memory>

namespace iv {
namespace {
Json firstLine(const fs::path& path,char end='\n') {
    std::ifstream in(path);
    std::string line;
    if(std::getline(in,line,end) && !line.empty()) return line;
    return nullptr;
}

Json osName() {
    std::ifstream in("/etc/os-release");
    std::string line;
    while(std::getline(in,line)) {
        if(line.rfind("PRETTY_NAME=",0)!=0) continue;
        auto text=line.substr(12);
        if(text.size()>=2 && (text.front()=='"' || text.front()=='\'') && text.back()==text.front())
            text=text.substr(1,text.size()-2);
        return text;
    }
    return nullptr;
}

Json counter(const fs::path& path) {
    uint64_t n;
    if(std::ifstream(path)>>n) return n;
    return nullptr;
}

Json linkFields(const std::string& name,unsigned flags) {
    auto root=fs::path("/sys/class/net")/name;
    auto carrier=counter(root/"carrier");
    Json stats=Json::object();
    for(auto field:{"rx_packets","tx_packets","rx_errors","tx_errors","rx_dropped","tx_dropped"})
        stats[field]=counter(root/"statistics"/field);
    return {{"type",counter(root/"type")},{"up",bool(flags&IFF_UP)},
            {"state",firstLine(root/"operstate")},{"statistics",std::move(stats)},
            {"carrier",carrier.is_null()?Json(nullptr):Json(carrier==1)},{"addresses",Json::array()}};
}

Json interfaces() {
    ifaddrs* first=nullptr;
    if(::getifaddrs(&first)!=0) return nullptr;
    std::unique_ptr<ifaddrs,decltype(&::freeifaddrs)> release(first,&::freeifaddrs);
    Json links=Json::object();
    for(auto* p=first;p;p=p->ifa_next) {
        if(!p->ifa_name) continue;
        std::string name=p->ifa_name;
        if(!links.contains(name)) links[name]=linkFields(name,p->ifa_flags);
        if(!p->ifa_addr) continue;
        int family=p->ifa_addr->sa_family;
        const void* addr=nullptr;
        if(family==AF_INET) addr=&reinterpret_cast<sockaddr_in*>(p->ifa_addr)->sin_addr;
        else if(family==AF_INET6) addr=&reinterpret_cast<sockaddr_in6*>(p->ifa_addr)->sin6_addr;
        char text[INET6_ADDRSTRLEN];
        if(addr && ::inet_ntop(family,addr,text,sizeof text))
            links[name]["addresses"].push_back(std::string(text));
    }
    return links;
}

Json configuredCan(const Json& config,const Json& links) {
    auto io=config.find("io");
    if(io==config.end() || !io->is_object() || !io->contains("interface") ||
       !io->at("interface").is_string()) return nullptr;
    auto name=io->at("interface").get<std::string>();
    Json can={{"interface",name},{"expected_bitrate",io->value("bitrate",Json(nullptr))},
              {"present",nullptr},{"is_can",nullptr},{"up",nullptr},{"state",nullptr},{"statistics",nullptr}};
    if(!links.is_object()) return can;
    can["present"]=links.contains(name);
    if(!links.contains(name)) return can;
    const auto& link=links.at(name);
    if(link.at("type").is_number()) can["is_can"]=link.at("type")==ARPHRD_CAN;
    for(auto k:{"up","state","statistics"}) can[k]=link.at(k);
    can["controller"]=nullptr;
    if(can.at("is_can")==true) {
        try {can["controller"]=canLinkInfo(name);}
        catch(const std::exception& e) {can["controller_error"]=e.what();}
    }
    return can;
}

// 仅按设备节点查找可见描述符，不返回进程命令行或其它文件路径。
// 无权限、进程更替和限时截断均可能造成漏记，不能据空列表认定总线无人使用。
void visibleOwners(Json& serial,const fs::path& port) {
    const auto until=monoMs()+200;
    bool partial=false;
    auto opened=[&](const fs::path& dir)->Json {
        std::error_code ec;
        bool complete=true;
        for(fs::directory_iterator it(dir,ec),end; !ec && it!=end;it.increment(ec)) {
            if(monoMs()>=until) return nullptr;
            std::error_code err;
            auto target=fs::read_symlink(it->path(),err);
            if(err) complete=false;
            else if(target==port) return true;
        }
        if(ec || !complete) return nullptr;
        return false;
    };
    auto self=opened("/proc/self/fd");
    serial["self_open"]=self;
    auto& pids=serial["visible_pids"];
    pids=Json::array();
    if(self==true) pids.push_back(::getpid());
    std::error_code ec;
    for(fs::directory_iterator it("/proc",ec),end; !ec && it!=end;it.increment(ec)) {
        if(monoMs()>=until || pids.size()>=128) {partial=true;break;}
        auto file=it->path().filename().string();
        if(file.find_first_not_of("0123456789")!=std::string::npos) continue;
        int pid=std::stoi(file);
        if(pid==::getpid()) continue;
        auto match=opened(it->path()/"fd");
        if(match.is_null()) partial=true;
        else if(match==true) pids.push_back(pid);
    }
    serial["scan_incomplete"]=bool(ec) || partial || self.is_null();
}

Json configuredSerial(const Json& config) {
    auto light=config.find("light");
    if(light==config.end() || !light->is_object() || !light->contains("port") ||
       !light->at("port").is_string()) return nullptr;
    auto name=light->at("port").get<std::string>();
    Json serial={{"port",name},{"present",nullptr},{"character_device",nullptr},
                 {"readable",nullptr},{"writable",nullptr},{"self_open",nullptr},
                 {"visible_pids",nullptr},{"scan_incomplete",true}};
    if(name.rfind("/dev/",0)!=0 || name.find('\0')!=std::string::npos) return serial;
    std::error_code ec;
    auto port=fs::canonical(name,ec);
    if(ec) {
        if(ec==std::errc::no_such_file_or_directory) serial["present"]=false;
        return serial;
    }
    struct stat info{};
    if(port.string().rfind("/dev/",0)!=0 || ::stat(port.c_str(),&info)!=0) return serial;
    serial["present"]=true;
    serial["character_device"]=bool(S_ISCHR(info.st_mode));
    if(!S_ISCHR(info.st_mode)) return serial;
    serial["owner_uid"]=info.st_uid;
    serial["owner_gid"]=info.st_gid;
    auto allowed=[&](int mode)->Json {
        if(::access(port.c_str(),mode)==0) return true;
        if(errno==EACCES || errno==EROFS) return false;
        return nullptr;
    };
    serial["readable"]=allowed(R_OK);
    serial["writable"]=allowed(W_OK);
    visibleOwners(serial,port);
    return serial;
}
} // namespace

Json boardInventory(const Json& config) {
    Json board={{"utc_ms",utcMs()},{"model",nullptr},{"os",nullptr},{"kernel",nullptr},
                {"arch",nullptr},{"uid",::getuid()},{"gid",::getgid()},{"network",nullptr},
                {"can",nullptr},{"serial",nullptr}};
    struct utsname sys{};
    if(::uname(&sys)==0) {
        board["kernel"]=sys.release;
        board["arch"]=sys.machine;
    }
    auto collect=[&](const char* field,auto read) {
        try {board[field]=read();}
        catch(const std::exception&) {board[field]=nullptr;}
    };
    collect("model",[]{return firstLine("/proc/device-tree/model",'\0');});
    collect("os",osName);
    collect("network",interfaces);
    collect("can",[&]{return configuredCan(config,board.at("network"));});
    collect("serial",[&]{return configuredSerial(config);});
    // 操作系统可以返回非 UTF-8 的网卡名。隔离这些字符，避免阻塞整份诊断导出。
    return Json::parse(board.dump(-1,' ',false,Json::error_handler_t::replace));
}
} // namespace iv
