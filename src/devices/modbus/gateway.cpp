#include "devices/internal.hpp"
#include <arpa/inet.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#include <cerrno>
#include <cmath>
#include <cstring>
#include <limits>
#include <system_error>

namespace iv {
using namespace device;

void Devices::Impl::pack(const Gate& g) {
    Words words{};
    auto put=[&](size_t pos,uint32_t value) {
        words[pos]=static_cast<uint16_t>(value>>16);
        words[pos+1]=static_cast<uint16_t>(value);
    };
    const bool confirmed=g.ro && can.feedback==can.command;
    // FC04 v3 carries raw sensor counts. v2 remains in hundredths of a lux.
    words[0]=benchMode?3:2;
    words[1]=static_cast<uint16_t>(supervisor.state);
    words[2]=static_cast<uint16_t>(commit.decision);
    const bool fresh=g.fresh && (benchMode?light.rawValue.has_value():light.lux.has_value());
    words[3]=g.camera | (g.linked<<1) | (fresh<<2) | ((!benchMode && fresh && g.within)<<3) |
             (g.current<<4) | (industrial<<5) | (commit.score.has_value()<<6) | (confirmed<<7);
    if (g.linked) words[4]=can.raw&15;
    if (confirmed) words[5]=can.feedback&15;
    if (fresh) put(6,benchMode?*light.rawValue:static_cast<uint32_t>(std::llround(*light.lux*100.0)));
    put(8,commit.seq);
    if (commit.score) {
        uint32_t bits;
        static_assert(sizeof(float)==sizeof bits && std::numeric_limits<float>::is_iec559);
        std::memcpy(&bits,&*commit.score,sizeof bits);
        put(10,bits);
    }
    for (size_t i=0;i<commit.counts.size();++i) put(12+2*i,commit.counts[i]);
    serial=snapshotCounter->fetch_add(1,std::memory_order_relaxed)+1;
    put(20,serial);
    put(22,process);
    if (commit.id.size()==32) {
        for (size_t i=0;i<16;++i)
            words[24+i]=(uint8_t(commit.id[2*i])<<8) | uint8_t(commit.id[2*i+1]);
    }
    latest=words;
}

namespace {
constexpr int maxPeers=16;
constexpr int idleMs=3000, frameMs=250, sendMs=1000, queryGapMs=10;

void checkSocket(int result,const char* action) {
    if (result<0) throw std::system_error(errno,std::generic_category(),action);
}
bool transient() {
    return errno==EINTR || errno==EAGAIN || errno==EWOULDBLOCK;
}
struct Socket {
    int fd=-1;
    Socket()=default;
    Socket(const Socket&)=delete;
    Socket& operator=(const Socket&)=delete;
    void close() {
        if (fd>=0) ::close(fd);
        fd=-1;
    }
    ~Socket() { close(); }
};

enum class Read { Pending, Closed, Invalid, Complete };
struct Peer : Socket {
    // 一次只接收一帧。应答发完前不再读取，也不在用户态排队。
    uint8_t data[260]{};
    size_t have=0, need=7, sent=0, length=0;
    int64_t deadline=0, nextRead=0;

    void beginRead(int64_t now,int gap) {
        have=sent=length=0;
        need=7;
        deadline=now+idleMs;
        nextRead=now+gap;
    }
    unsigned word(size_t i) const { return (unsigned(data[i])<<8)|data[i+1]; }
    Read receive(int unit,int64_t now) {
        auto n=::recv(fd,data+have,need-have,0);
        if (n<0 && transient()) return Read::Pending;
        if (n<=0) return Read::Closed;
        if (!have) deadline=now+frameMs;
        have+=static_cast<size_t>(n);
        if (have<need) return Read::Pending;
        if (need==7) {
            // MBAP 长度包含单元号和功能码，协议或单元不匹配时直接断开。
            if (word(2)!=0 || word(4)<2 || word(4)>254 || data[6]!=unit)
                return Read::Invalid;
            need=6+word(4);
            return Read::Pending;
        }
        return Read::Complete;
    }
    uint8_t exception() const {
        if (data[7]!=4) return 1;
        if (have!=12 || word(10)<1 || word(10)>125) return 3;
        if (word(8)+word(10)>Words{}.size()) return 2;
        return 0;
    }
    void reply(uint8_t error,const Words& snapshot,int64_t now) {
        // 原地保留事务号、协议号、单元号，所有响应的长度均小于 256。
        if (error) {
            data[7]|=0x80;
            data[8]=error;
            length=9;
        } else {
            const auto address=word(8), count=word(10);
            data[8]=static_cast<uint8_t>(2*count);
            for (unsigned i=0;i<count;++i) {
                uint16_t value=snapshot[address+i];
                data[9+2*i]=static_cast<uint8_t>(value>>8);
                data[10+2*i]=static_cast<uint8_t>(value);
            }
            length=9+2*count;
        }
        data[4]=0;
        data[5]=static_cast<uint8_t>(length-6);
        deadline=now+sendMs;
    }
    void writeReply(int64_t now) {
        auto n=::send(fd,data+sent,length-sent,MSG_NOSIGNAL);
        if (n<0 && transient()) return;
        if (n<=0) { close(); return; }
        sent+=static_cast<size_t>(n);
        if (sent==length) beginRead(now,queryGapMs);
    }
};
} // namespace

void Devices::Impl::runTcp() {
    sockaddr_in address{};
    address.sin_family=AF_INET;
    address.sin_port=htons(static_cast<uint16_t>(tcpConfig.port));
    inet_pton(AF_INET,tcpConfig.bindIp.c_str(),&address.sin_addr);
    Backoff backoff;
    while (!stop) {
        try {
            Socket listener;
            listener.fd=::socket(AF_INET,SOCK_STREAM|SOCK_NONBLOCK|SOCK_CLOEXEC,0);
            checkSocket(listener.fd,"TCP socket");
            int yes=1;
            checkSocket(::setsockopt(listener.fd,SOL_SOCKET,SO_REUSEADDR,&yes,sizeof yes),
                        "TCP SO_REUSEADDR");
            checkSocket(::bind(listener.fd,reinterpret_cast<sockaddr*>(&address),sizeof address),
                        "TCP bind");
            checkSocket(::listen(listener.fd,maxPeers),"TCP listen");
            {
                Lock guard(mu);
                listening=true;
                tcpError.clear();
                event("tcp","LISTENING",{{"bind",tcpConfig.bindIp},{"port",tcpConfig.port},{"unit",tcpConfig.unit},
                                          {"session",process}});
            }
            std::array<Peer,maxPeers> peers;
            std::array<pollfd,maxPeers+2> fds{};
            fds[0]={stopFd,POLLIN,0};
            int64_t nextRefresh=0;
            auto started=monoMs();
            while (!stop) {
                auto now=monoMs();
                if (now-started>=1000) backoff.seconds=1;
                // 无查询、无设备新数据时也撤销过期的状态位。
                if (now>=nextRefresh) {
                    Lock guard(mu);
                    now=monoMs();
                    refresh(now);
                    nextRefresh=now+50;
                }
                auto until=nextRefresh;
                Peer* freePeer=nullptr;
                for (size_t i=0;i<peers.size();++i) {
                    auto& peer=peers[i];
                    auto& p=fds[2+i];
                    p={-1,0,0};
                    if (peer.fd>=0 && now>=peer.deadline) peer.close();
                    if (peer.fd<0) {
                        freePeer=&peer;
                        continue;
                    }
                    until=std::min(until,peer.deadline);
                    if (peer.length) p={peer.fd,POLLOUT,0};
                    else if (now>=peer.nextRead) p={peer.fd,POLLIN,0};
                    else until=std::min(until,peer.nextRead);
                }
                fds[1]={freePeer?listener.fd:-1,POLLIN,0};
                int n=::poll(fds.data(),fds.size(),static_cast<int>(until-now));
                if (n<0 && errno==EINTR) continue;
                checkSocket(n,"TCP poll");
                if (stop || fds[0].revents) return;
                if (fds[1].revents&(POLLERR|POLLHUP|POLLNVAL))
                    throw std::runtime_error("TCP_LISTENER_ERROR");
                now=monoMs();
                if (freePeer && (fds[1].revents&POLLIN)) {
                    sockaddr_in remote{};
                    socklen_t length=sizeof remote;
                    int fd=::accept4(listener.fd,reinterpret_cast<sockaddr*>(&remote),&length,
                                     SOCK_NONBLOCK|SOCK_CLOEXEC);
                    if (fd>=0) {
                        char ip[INET_ADDRSTRLEN]{};
                        if(!tcpConfig.allowedClient.empty() &&
                           (remote.sin_family!=AF_INET || !inet_ntop(AF_INET,&remote.sin_addr,ip,sizeof ip) ||
                            tcpConfig.allowedClient!=ip)) {
                            ::close(fd);
                            Lock guard(mu);
                            ++deniedClients;
                            ++rejected;
                        } else {
                            freePeer->fd=fd;
                            freePeer->beginRead(now,0);
                        }
                    } else if (!transient() && errno!=ECONNABORTED)
                        checkSocket(fd,"TCP accept");
                }
                for (size_t i=0;i<peers.size();++i) {
                    auto flags=fds[2+i].revents;
                    if (!flags) continue;
                    auto& peer=peers[i];
                    if ((flags&(POLLERR|POLLHUP|POLLNVAL)) || now>=peer.deadline) {
                        peer.close();
                        continue;
                    }
                    if (flags&POLLOUT) {
                        peer.writeReply(now);
                        continue;
                    }
                    auto result=peer.receive(tcpConfig.unit,now);
                    if (result==Read::Pending) continue;
                    if (result!=Read::Complete) {
                        peer.close();
                        if (result==Read::Invalid) { Lock guard(mu); ++rejected; }
                        continue;
                    }
                    auto error=peer.exception();
                    Words snapshot{};
                    {
                        Lock guard(mu);
                        if (error) ++rejected;
                        else {
                            ++queries;
                            lastQuery=utcMs();
                            // Sample validity at request time, including after a device goes stale.
                            refresh(monoMs());
                            snapshot=latest;
                        }
                    }
                    peer.reply(error,snapshot,now);
                }
            }
        } catch (const std::exception& error) {
            {
                Lock guard(mu);
                listening=false;
                if (tcpError!=error.what()) {
                    tcpError=error.what();
                    event("tcp","LISTEN_FAILED",{{"reason",tcpError},{"bind",tcpConfig.bindIp},
                                                  {"port",tcpConfig.port},{"session",process}});
                }
            }
            if (!stop) wait(backoff.next(),true);
        }
    }
}
} // namespace iv
