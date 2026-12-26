#include "camera/capture/inventory.hpp"
#include "camera/capture/v4l2_detail.hpp"
#include <cstring>
#include <fstream>
#include <system_error>

namespace iv::v4l2_detail {
namespace {
std::string text(const __u8* data,size_t length) {
    auto s=reinterpret_cast<const char*>(data);
    return {s,strnlen(s,length)};
}
} // namespace

std::string identity(int fd) {
    v4l2_capability c{};
    if(ctl(fd,VIDIOC_QUERYCAP,&c)<0) return {};
    auto flags=(c.capabilities&V4L2_CAP_DEVICE_CAPS)?c.device_caps:c.capabilities;
    auto bus=text(c.bus_info,sizeof c.bus_info);
    if(!(flags&V4L2_CAP_VIDEO_CAPTURE) || !(flags&V4L2_CAP_STREAMING) || bus.rfind("usb-",0)!=0) return {};
    return text(c.card,sizeof c.card)+"@"+bus;
}

std::string choose(const Json& camera) {
    auto path=camera.at("device").get<std::string>();
    if(!path.empty() && path!="auto") return path;
    auto nodes=inventory().at("cameras");
    if(nodes.size()!=1) throw std::runtime_error("请连接一台 USB 相机，或在配方中指定采集节点");
    return nodes.front().at("device").get<std::string>();
}

void Uvc::call(unsigned long op,void* arg,const std::string& what) {
    if(ctl(fd.value,op,arg)<0) throw std::system_error(errno,std::generic_category(),device+" "+what);
}
} // namespace iv::v4l2_detail

namespace iv {
Json inventory() {
    Json list=Json::array();
    std::error_code error;
    for(fs::directory_iterator i("/sys/class/video4linux",error),end;!error&&i!=end;i.increment(error)) {
        auto path=i->path();
        std::error_code ec;
        if(fs::canonical(path/"device/subsystem",ec).filename()!="usb") continue;
        std::string device="/dev/"+path.filename().string();
        v4l2_detail::Fd fd(device);
        if(fd.value<0) {
            int index=-1;
            std::ifstream(path/"index")>>index;
            if(index==0) list.push_back({{"device",device},{"error","无法打开，请检查权限"}});
            continue;
        }
        auto id=v4l2_detail::identity(fd.value);
        if(!id.empty()) list.push_back({{"device",device},{"identity",id}});
    }
    Json net=Json::array(), serial=Json::array();
    for(auto& entry:fs::directory_iterator("/sys/class/net")) net.push_back(entry.path().filename().string());
    for(auto& entry:fs::directory_iterator("/dev")) {
        auto s=entry.path().filename().string();
        if(s.rfind("ttyS",0)==0||s.rfind("ttyUSB",0)==0||s.rfind("ttyACM",0)==0) serial.push_back(entry.path().string());
    }
    return {{"cameras",list},{"network",net},{"serial",serial}};
}
} // namespace iv
