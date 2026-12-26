#include "devices/can/can_transport.hpp"
#include "devices/traffic.hpp"
#include "devices/board_inventory.hpp"
#include <linux/can.h>
#include <linux/can/error.h>
#include <linux/can/netlink.h>
#include <linux/can/raw.h>
#include <linux/rtnetlink.h>
#include <net/if.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <cstddef>
#include <unistd.h>
#include <cerrno>
#include <cstring>
#include <system_error>


namespace iv {
namespace device {
CanSocket::CanSocket(int family,int protocol)
    :fd(::socket(family,(family==AF_UNIX?SOCK_DGRAM:SOCK_RAW)|SOCK_NONBLOCK|SOCK_CLOEXEC,protocol)) {
    if(fd<0) throw std::system_error(errno,std::generic_category(),"socket");
}
CanSocket::~CanSocket() { ::close(fd); }

CanOwner::CanOwner(const std::string& name):lease(AF_UNIX,0),interface(name) {
    if(name.empty() || name.size()>=IFNAMSIZ || name.find('\0')!=std::string::npos)
        throw std::invalid_argument("CAN_INTERFACE_NAME");
    // Linux 抽象套接字按网络命名空间和接口名互斥。进程退出，内核释放名字。
    sockaddr_un addr{};
    addr.sun_family=AF_UNIX;
    auto key="IndustrialVision.can."+name;
    std::memcpy(addr.sun_path+1,key.data(),key.size());
    const auto len=static_cast<socklen_t>(offsetof(sockaddr_un,sun_path)+1+key.size());
    if(::bind(lease.fd,reinterpret_cast<sockaddr*>(&addr),len)<0)
        throw std::system_error(errno,std::generic_category(),"CAN_INTERFACE_LOCK");
}
} // namespace device

namespace {
void check(bool ok,const char* name) {
    if (!ok) throw std::system_error(errno,std::generic_category(),name);
}
void require(bool ok,const char* error) {
    if (!ok) throw std::runtime_error(error);
}
rtattr* attr(rtattr* current,int length,int type) {
    for (;RTA_OK(current,length);current=RTA_NEXT(current,length))
        if ((current->rta_type&NLA_TYPE_MASK)==type) return current;
    throw std::runtime_error("CAN_LINK_INFO_MISSING");
}
rtattr* nested(rtattr* parent,int type) {
    return attr(static_cast<rtattr*>(RTA_DATA(parent)),RTA_PAYLOAD(parent),type);
}
template<typename T> T readAttr(rtattr* a) {
    T value{};
    require(RTA_PAYLOAD(a)>=sizeof value,"CAN_LINK_INFO_SHORT");
    std::memcpy(&value,RTA_DATA(a),sizeof value);
    return value;
}
// 仅查询内核接口状态，不修改控制器模式、速率或从站配置。
struct Link {bool up; uint32_t bitrate,flags,state; bool virt=false;};
Link linkInfo(unsigned index) {
    device::CanSocket sock(AF_NETLINK,NETLINK_ROUTE);
    struct Request { nlmsghdr head; ifinfomsg info; } q{};
    q.head.nlmsg_len=sizeof q;
    q.head.nlmsg_type=RTM_GETLINK;
    q.head.nlmsg_flags=NLM_F_REQUEST;
    q.info.ifi_index=static_cast<int>(index);
    sockaddr_nl kernel{};
    kernel.nl_family=AF_NETLINK;
    check(::sendto(sock.fd,&q,sizeof q,0,reinterpret_cast<sockaddr*>(&kernel),sizeof kernel)>=0,
          "RTM_GETLINK");
    pollfd p{sock.fd,POLLIN,0};
    require(::poll(&p,1,200)>0,"CAN_LINK_INFO_TIMEOUT");
    alignas(nlmsghdr) char buf[16384];
    int len=static_cast<int>(::recv(sock.fd,buf,sizeof buf,0));
    auto* header=reinterpret_cast<nlmsghdr*>(buf);
    require(len>0 && NLMSG_OK(header,len) && header->nlmsg_type==RTM_NEWLINK &&
            header->nlmsg_len>=NLMSG_LENGTH(sizeof(ifinfomsg)),"CAN_LINK_INFO_INVALID");
    auto* info=static_cast<ifinfomsg*>(NLMSG_DATA(header));
    require(info->ifi_index==q.info.ifi_index,"CAN_LINK_INVALID");
    auto* link=attr(IFLA_RTA(info),IFLA_PAYLOAD(header),IFLA_LINKINFO);
    auto* kind=nested(link,IFLA_INFO_KIND);
    if(RTA_PAYLOAD(kind)>=5 && std::memcmp(RTA_DATA(kind),"vcan",5)==0)
        return {bool(info->ifi_flags&IFF_UP),0,0,0,true};
    require(RTA_PAYLOAD(kind)>=4 && std::memcmp(RTA_DATA(kind),"can",4)==0,"CAN_LINK_NOT_PHYSICAL");
    auto* data=nested(link,IFLA_INFO_DATA);
    auto timing=readAttr<can_bittiming>(nested(data,IFLA_CAN_BITTIMING));
    auto mode=readAttr<can_ctrlmode>(nested(data,IFLA_CAN_CTRLMODE));
    auto status=readAttr<uint32_t>(nested(data,IFLA_CAN_STATE));
    return {bool(info->ifi_flags&IFF_UP),timing.bitrate,mode.flags,status};
}

Json trace(const can_frame& f,const char* direction) {
    return {{"mono_ms",monoMs()},{"dir",direction},{"id",f.can_id},{"dlc",int(f.can_dlc)},
            {"bytes",std::vector<uint8_t>(f.data,f.data+8)}};
}
} // namespace

Json canLinkInfo(const std::string& name) {
    auto index=if_nametoindex(name.c_str());
    check(index!=0,"if_nametoindex");
    auto link=linkInfo(index);
    require(!link.virt,"CAN_LINK_NOT_PHYSICAL");
    const char* states[]={"active","warning","passive","bus_off","stopped","sleeping"};
    return {{"bitrate",link.bitrate},{"mode_flags",link.flags},{"state_code",link.state},
            {"state",link.state<6?states[link.state]:"unknown"},{"up",link.up}};
}

namespace device {
CanTransport::CanTransport(const CanOwner& owner,int address,int bitrate,int timeoutMs,Access mode,Traffic* capture)
    :sock(PF_CAN,CAN_RAW),node(address),timeout(timeoutMs),access(mode),traceLog(capture) {
    require(node>=1 && node<=255 && timeout>0 && timeout<=300,"CAN_REQUEST_PARAMETERS");
    auto index=if_nametoindex(owner.interface.c_str());
    check(index!=0,"if_nametoindex");
    auto link=linkInfo(index);
    require(link.up,"CAN_LINK_DOWN");
    virt=link.virt;
    if(virt) require(access==Access::ReadOnly,"CAN_LINK_NOT_PHYSICAL");
    else {
        require(link.bitrate==static_cast<unsigned>(bitrate),"CAN_BITRATE_MISMATCH");
        require(!(link.flags&(CAN_CTRLMODE_LOOPBACK|CAN_CTRLMODE_LISTENONLY|CAN_CTRLMODE_FD)),
                "CAN_MODE_UNSUPPORTED");
        require(link.state<CAN_STATE_BUS_OFF,"CAN_BUS_OFF");
    }
    int off=0;
    can_filter filters[3]{};
    for (unsigned i=0;i<3;++i) {
        filters[i].can_id=((i+1)<<8)|static_cast<unsigned>(node);
        filters[i].can_mask=CAN_SFF_MASK|CAN_EFF_FLAG|CAN_RTR_FLAG;
    }
    can_err_mask_t errors=CAN_ERR_BUSOFF|CAN_ERR_RESTARTED|CAN_ERR_TX_TIMEOUT;
    check(::setsockopt(sock.fd,SOL_CAN_RAW,CAN_RAW_RECV_OWN_MSGS,&off,sizeof off)==0,"CAN_SELF");
    check(::setsockopt(sock.fd,SOL_CAN_RAW,CAN_RAW_FILTER,filters,sizeof filters)==0,"CAN_FILTER");
    check(::setsockopt(sock.fd,SOL_CAN_RAW,CAN_RAW_ERR_FILTER,&errors,sizeof errors)==0,"CAN_ERRORS");
    sockaddr_can addr{};
    addr.can_family=AF_CAN;
    addr.can_ifindex=static_cast<int>(index);
    check(::bind(sock.fd,reinterpret_cast<sockaddr*>(&addr),sizeof addr)==0,"CAN_BIND");
}

int CanTransport::receive(unsigned expected) {
    can_frame f{};
    iovec iov{&f,sizeof f};
    msghdr msg{};
    msg.msg_iov=&iov;
    msg.msg_iovlen=1;
    auto got=::recvmsg(sock.fd,&msg,MSG_DONTWAIT);
    if(got<0 && errno==EAGAIN) return -1;
    if(got<0 && errno==EINTR && expected) return -1;
    check(got>=0,"CAN_RECV");
    if(traceLog) traceLog->frame(f,false,msg.msg_flags);
    lastRx=trace(f,"RX");
    require(!(f.can_id&CAN_ERR_FLAG),"CAN_ERROR_FRAME");
    require(!(msg.msg_flags&MSG_CONFIRM) && (virt || !(msg.msg_flags&MSG_DONTROUTE)),"CAN_LOCAL_SENDER");
    require(expected!=0,"CAN_UNSOLICITED");
    bool valid=got==CAN_MTU && !(msg.msg_flags&MSG_TRUNC) && f.can_dlc==8;
    // 只读探测跳过无关、残缺帧，绝不延长请求截止时间。工位与点动检测到歧义立即失效。
    if(access==Access::ReadOnly && (!valid || f.can_id!=expected)) return -1;
    require(valid,"CAN_INVALID_FRAME");
    require(f.can_id==expected,"CAN_UNSOLICITED");
    return f.data[0]&15;
}

void CanTransport::send(int function,int value) {
    // 同 ID 无事务号，排队帧或第二主站报文会使本次会话失去同步。
    receive(0);
    can_frame f{};
    f.can_id=static_cast<canid_t>((function<<8)|node);
    f.can_dlc=8;
    f.data[0]=static_cast<uint8_t>(value);
    lastTx=trace(f,"TX");
    lastRx=nullptr;
    deadline=monoUs()+timeout*1000;
    check(::write(sock.fd,&f,sizeof f)==CAN_MTU,"CAN_SEND");
    if(traceLog) traceLog->frame(f,true,0);
}

int CanTransport::reply(int function) {
    for(;;) {
        const auto left=deadline-monoUs();
        if(left<=0) throw CanTimeout();
        pollfd p{sock.fd,POLLIN,0};
        int n=::poll(&p,1,static_cast<int>((left+999)/1000));
        if(n<0 && errno==EINTR) continue;
        check(n>=0,"CAN_POLL");
        require(!(p.revents&(POLLERR|POLLHUP|POLLNVAL)),"CAN_INTERFACE_ERROR");
        if(!n) continue;
        auto bits=receive(static_cast<canid_t>((function<<8)|node));
        if(monoUs()>=deadline) throw CanTimeout();
        if(bits>=0) return bits;
    }
}

int CanTransport::readInputs() { send(3); return reply(3); }
int CanTransport::readRelays() { send(2); return reply(2); }
void CanTransport::beginWrite(int mask) {
    require(access!=Access::ReadOnly && !virt,"CAN_READ_ONLY");
    require(mask>=0 && mask<=15,"CAN_OUTPUT_MASK");
    if(access==Access::UnloadedBench) require((mask&(mask-1))==0,"CAN_SINGLE_CHANNEL_ONLY");
    send(1,mask);
}
int CanTransport::finishWrite() { return reply(1); }
} // namespace device
} // namespace iv
