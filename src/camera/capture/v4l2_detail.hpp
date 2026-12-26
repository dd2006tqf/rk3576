#pragma once
#include "common/files.hpp"
#include "camera/source.hpp"
#include "camera/capture/rga_yuyv.hpp"
#include "common/worker.hpp"
#include <atomic>
#include <cerrno>
#include <deque>
#include <exception>
#include <fcntl.h>
#include <future>
#include <linux/videodev2.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

namespace iv::v4l2_detail {
struct Fd {
    int value;
    explicit Fd(const std::string& path):value(::open(path.c_str(),O_RDWR|O_NONBLOCK|O_CLOEXEC)) {}
    Fd(const Fd&)=delete;
    ~Fd(){if(value>=0) ::close(value);}
};

struct Mapping {
    void* data=MAP_FAILED;
    size_t length=0;
    ~Mapping(){if(data!=MAP_FAILED) ::munmap(data,length);}
    Mapping()=default;
    Mapping(const Mapping&)=delete;
};

inline int ctl(int fd,unsigned long op,void* arg) {
    int r;
    do { r=::ioctl(fd,op,arg); } while(r<0 && errno==EINTR && op!=VIDIOC_DQBUF);
    return r;
}
std::string identity(int fd);
std::string choose(const Json& camera);

using Milliseconds=std::chrono::duration<double,std::milli>;

// 持有驱动缓冲时只记录标量，归还后再组装元数据并调用订阅者。
struct Capture {
    Clock::time_point dequeued;
    std::optional<double> held,decode,csc;
    std::optional<size_t> validBytes,rowPadding,padding,output;
    const char* path="mmap";
    const char* reason=nullptr;
    int queueError=0;
    size_t copied=0;
};

struct Timer {
    std::optional<double>& ms;
    Clock::time_point start=Clock::now();
    ~Timer(){ ms=Milliseconds(Clock::now()-start).count(); }
};

struct Packet {
    v4l2_buffer buffer{};
    Frame frame;
    Capture sample;
    cv::Mat input;
    bool warming=false;
    const char* failure=nullptr;
    std::exception_ptr pending;
};

class Uvc final: public Source {
public:
    explicit Uvc(const Json& cfg);
    ~Uvc() override;
    std::optional<Frame> next(int timeoutMs) override;
    bool setFaceExposure(FaceSetting target) override;

private:
    // Destruction order matters. Release the receiver and RGA handles
    // before unmapping the driver's buffers and finally closing the device.
    std::string session=uid(),device;
    Fd fd;
    std::vector<Mapping> maps;
    std::unique_ptr<RgaYuyv> rga;
    bool pair=false;
    std::string fallback;
    v4l2_pix_format fmt{};
    Json info,expected;
    int64_t controlReadAt=0;
    bool detecting=false,autoPilot=false;
    bool faceEnabled=false,restorePending=false;
    FaceSetting face{};
    std::optional<int> originalTicks;
    uint64_t seq=0,bad=0,dropped=0,dequeues=0;
    std::optional<uint32_t> last;
    std::deque<Clock::time_point> arrivals;
    int warmup;
    std::atomic<bool> closing{false};
    std::unique_ptr<Worker> receiver;
    std::future<Packet> ahead;

    void call(unsigned long op,void* arg,const std::string& what);
    void controls(bool apply);
    int exposureTime();
    void checkRange(uint32_t id,int value);
    void writeExposure(uint32_t id,int value);
    void restoreExposure();

    cv::Mat inputView(const v4l2_buffer& b,bool warming,Capture& sample) const;
    cv::Mat decode(const cv::Mat& view,Capture& sample) const;
    std::optional<uint32_t> gapFor(uint32_t sequence);
    Json report(const v4l2_buffer& b,const Frame& frame,const Capture& sample,
                bool warming,const std::optional<uint32_t>& gap,const char* failure);

    Packet receive(int64_t deadline);
    void prefetch();
    Packet take(int64_t deadline);
};
} // namespace iv::v4l2_detail
