#include "camera/capture/v4l2_detail.hpp"
#include "camera/source_detail.hpp"
#include "common/config.hpp"
#include <algorithm>
#include <cerrno>
#include <climits>
#include <cstdio>
#include <poll.h>
#include <system_error>

namespace iv::v4l2_detail {
namespace {
v4l2_buffer buffer(unsigned index=0) {
    v4l2_buffer b{};
    b.type=V4L2_BUF_TYPE_VIDEO_CAPTURE;
    b.memory=V4L2_MEMORY_MMAP;
    b.index=index;
    return b;
}

struct Lease {
    int fd;
    unsigned index;
    Capture& sample;
    ~Lease() {
        auto q=buffer(index);
        if(ctl(fd,VIDIOC_QBUF,&q)<0) sample.queueError=errno;
        else sample.held=Milliseconds(Clock::now()-sample.dequeued).count();
    }
};
} // namespace

Uvc::Uvc(const Json& cfg):device(choose(cfg.at("camera"))),fd(device),
    warmup(cfg.at("camera").value("warmup_frames",20)) {
    if(fd.value<0) throw std::system_error(errno,std::generic_category(),device+" 打开失败，请检查连接及 video 组权限");
    auto& camera=cfg.at("camera");
    auto id=identity(fd.value);
    if(id.empty() || (!camera.value("identity","").empty() && id!=camera["identity"]))
        throw std::runtime_error("USB 采集节点或相机身份不匹配");
    v4l2_format f{};
    f.type=V4L2_BUF_TYPE_VIDEO_CAPTURE;
    f.fmt.pix.width=camera.at("width").get<unsigned>();
    f.fmt.pix.height=camera.at("height").get<unsigned>();
    f.fmt.pix.pixelformat=camera.at("format")=="MJPG"?V4L2_PIX_FMT_MJPEG:V4L2_PIX_FMT_YUYV;
    f.fmt.pix.field=V4L2_FIELD_ANY;
    call(VIDIOC_S_FMT,&f,"设置格式");
    call(VIDIOC_G_FMT,&f,"读取格式");
    fmt=f.fmt.pix;
    if(!fmt.width || fmt.width>8192 || !fmt.height || fmt.height>8192 || !fmt.sizeimage ||
       (fmt.pixelformat!=V4L2_PIX_FMT_MJPEG && fmt.pixelformat!=V4L2_PIX_FMT_YUYV))
        throw std::runtime_error("相机返回不支持的格式");
    info={{"device",device},{"identity",id},{"width",fmt.width},{"height",fmt.height},
          {"stride",fmt.bytesperline},{"sizeimage",fmt.sizeimage},{"colorspace",fmt.colorspace},
          {"quantization",fmt.quantization},{"format",fmt.pixelformat==V4L2_PIX_FMT_MJPEG?"MJPG":"YUYV"}};
    const auto transfer=camera.value("transfer","direct");
    if(transfer=="copy_async") receiver=std::make_unique<Worker>();
    else if(transfer=="rga_pair") pair=true;
    else if(transfer!="direct" && transfer!="rga") throw std::invalid_argument("未知采集传输模式");
    info["transfer"]=transfer;
    if(camera.contains("fps")) {
        v4l2_streamparm requested{};
        requested.type=f.type;
        requested.parm.capture.timeperframe={1,camera.at("fps").get<unsigned>()};
        call(VIDIOC_S_PARM,&requested,"设置帧率");
        info["requested_fps"]=camera.at("fps");
    }
    v4l2_streamparm parameters{};
    parameters.type=f.type;
    info["actual_fps"]=nullptr;
    if(ctl(fd.value,VIDIOC_G_PARM,&parameters)==0) {
        const auto& period=parameters.parm.capture.timeperframe;
        if(period.numerator && period.denominator) {
            info["actual_fps"]=double(period.denominator)/period.numerator;
            info["timeperframe"]={period.numerator,period.denominator};
        }
    }
    if(!captureOnly(cfg) && camera.contains("fps") && info["actual_fps"]!=camera.at("fps"))
        throw std::runtime_error("帧率回读与检测配方不符");
    if(!captureOnly(cfg) && (info["width"]!=camera["width"] || info["height"]!=camera["height"] ||
                             info["format"]!=camera["format"])) throw std::runtime_error("协商参数与检测配方不符");
    expected=camera.value("controls",Json::object());
    detecting=!captureOnly(cfg);
    autoPilot=bench(cfg);
    faceEnabled=autoPilot && detecting && cfg.contains("bench_specs") && !cfg.contains("replay_input") &&
                expected.value("exposure_auto",-1)==V4L2_EXPOSURE_APERTURE_PRIORITY;
    controls(true);
    v4l2_requestbuffers r{};
    r.count=4; r.type=f.type; r.memory=V4L2_MEMORY_MMAP;
    call(VIDIOC_REQBUFS,&r,"申请视频缓冲区");
    if(!r.count || r.count>VIDEO_MAX_FRAME) throw std::runtime_error("缓冲区数量无效");
    maps=std::vector<Mapping>(r.count);
    for(unsigned i=0;i<r.count;++i) {
        auto b=buffer(i);
        call(VIDIOC_QUERYBUF,&b,"查询缓冲区");
        maps[i].length=b.length;
        maps[i].data=::mmap(nullptr,b.length,PROT_READ|PROT_WRITE,MAP_SHARED,fd.value,b.m.offset);
        if(maps[i].data==MAP_FAILED) throw std::system_error(errno,std::generic_category(),"映射视频内存");
    }
    if(pair || transfer=="rga") {
        Json diagnostic={{"ycbcr_enc",fmt.ycbcr_enc},{"field",fmt.field},{"exports",Json::array()}};
        std::vector<size_t> lengths;
        for(const auto& m:maps) lengths.push_back(m.length);
        try {rga=std::make_unique<RgaYuyv>(fd.value,fmt,lengths,diagnostic);}
        catch(const std::exception& e) {fallback=e.what();}
        info["rga"]=std::move(diagnostic);
    }
    for(unsigned i=0;i<r.count;++i) {
        auto b=buffer(i);
        call(VIDIOC_QBUF,&b,"视频缓冲入队");
    }
    call(VIDIOC_STREAMON,&r.type,"开始采集");
}

// direct 在租约内转色，copy_async 只复制有效字节，传给消费线程的图像持有自己的内存。
Packet Uvc::receive(int64_t deadline) {
    for(;;) {
        if(closing) throw std::runtime_error("相机已停流");
        auto left=deadline-monoMs();
        if(left<=0) throw std::runtime_error("相机等帧超时");
        pollfd p{fd.value,POLLIN,0};
        int n=::poll(&p,1,int(std::min<int64_t>(left,receiver?40:INT_MAX)));
        if(!n || (n<0 && errno==EINTR)) continue;
        if(n<0 || (p.revents&(POLLHUP|POLLERR|POLLNVAL)))
            throw std::runtime_error("相机断开或数据流异常");
        Packet packet;
        auto& b=packet.buffer;
        b=buffer();
        auto& frame=packet.frame;
        auto& sample=packet.sample;
        if(ctl(fd.value,VIDIOC_DQBUF,&b)<0) {
            if(errno==EAGAIN || errno==EINTR) continue;
            throw std::system_error(errno,std::generic_category(),"视频出队");
        }
        sample.dequeued=Clock::now();
        frame.mono=monoMs();
        frame.utc=utcMs();
        int64_t stamp=b.timestamp.tv_sec*1000LL+b.timestamp.tv_usec/1000;
        if((b.flags&V4L2_BUF_FLAG_TIMESTAMP_MASK)==V4L2_BUF_FLAG_TIMESTAMP_MONOTONIC &&
           stamp>0 && stamp<=frame.mono) {
            frame.utc-=frame.mono-stamp;
            frame.mono=stamp;
        }
        if(warmup>0) {
            --warmup;
            packet.warming=true;
            sample.path="warmup";
        }
        if(b.index>=maps.size()) packet.failure="invalid_buffer_index";
        else {
            Lease lease{fd.value,b.index,sample};
            try {
                auto view=inputView(b,packet.warming,sample);
                if(!view.empty() && receiver) {
                    // 对带行尾填充的 YUYV 逐行取有效像素，MJPG 去除尾部填充。
                    packet.input=view.clone();
                    sample.copied=view.total()*view.elemSize();
                } else if(!view.empty()) {
                    if(rga) {
                        try {
                            Timer timer{sample.csc};
                            auto converted=rga->convert(b.index,view,pair?&frame.bgr:nullptr);
                            if(pair) frame.rgaCandidate=std::move(converted);
                            else frame.bgr=std::move(converted);
                            sample.output=frame.bgr.total()*frame.bgr.elemSize()*(pair?2:1);
                            sample.path=pair?"dmabuf_rga_and_cpu":"dmabuf_rga";
                        } catch(const std::exception& e) {
                            // 释放整个会话的导出句柄后才回到普通 MMAP。当前帧不再交付。
                            rga.reset();
                            frame.bgr.release();
                            fallback=e.what();
                            std::replace(fallback.begin(),fallback.end(),'\n',' ');
                            std::replace(fallback.begin(),fallback.end(),'\r',' ');
                            sample.reason="rga_frame_discarded";
                        }
                    } else frame.bgr=decode(view,sample);
                }
            } catch(const cv::Exception&) {sample.reason="opencv_error";}
            catch(...) {
                packet.failure=receiver?"copy_error":"decode_error";
                packet.pending=std::current_exception();
            }
        }
        if(sample.queueError) packet.failure="qbuf_error";
        return packet;
    }
}

void Uvc::prefetch() {
    // 只提前取一帧，慢消费者不造成用户态队列增长。
    ahead=receiver->submit([this]{return receive(INT64_MAX);});
}

Packet Uvc::take(int64_t deadline) {
    if(!receiver) return receive(deadline);
    if(!ahead.valid()) prefetch();
    if(ahead.wait_for(std::chrono::milliseconds(deadline-monoMs()))!=std::future_status::ready)
        throw std::runtime_error("相机等帧超时");
    return ahead.get();
}

Uvc::~Uvc() {
    closing=true;
    if(receiver) receiver->stop();
    if(ahead.valid()) {
        try {
            auto q=ahead.get();
            if(captureListener) captureListener(report(q.buffer,q.frame,q.sample,q.warming,
                gapFor(q.buffer.sequence),q.failure?q.failure:"shutdown_before_decode"));
        } catch(...) {} // 停流时已经没有 next 调用接收异常。
    }
    try {restoreExposure();}
    catch(const std::exception& e) {std::fprintf(stderr,"关闭相机时恢复曝光失败 %s\n",e.what());}
    auto type=V4L2_BUF_TYPE_VIDEO_CAPTURE;
    ctl(fd.value,VIDIOC_STREAMOFF,&type);
}

std::optional<Frame> Uvc::next(int timeoutMs) {
    const auto deadline=monoMs()+timeoutMs;
    int errors=0;
    for(;;) {
        if(monoMs()>=deadline) throw std::runtime_error("相机等帧超时");
        auto packet=take(deadline);
        auto& frame=packet.frame;
        auto& sample=packet.sample;
        auto& b=packet.buffer;
        auto& failure=packet.failure;
        auto& pending=packet.pending;
        const auto warming=packet.warming;
        auto gap=gapFor(b.sequence);
        if(!failure && !packet.input.empty()) {
            try {
                prefetch();
                frame.bgr=decode(packet.input,sample);
            } catch(const cv::Exception&) {sample.reason="opencv_error";}
            catch(...) {
                failure="async_decode_error";
                pending=std::current_exception();
            }
        }
        if(sample.reason) {
            ++bad;
            if(!warming) ++errors;
        }
        if(sample.queueError) failure="qbuf_error";
        if(!failure && !frame.bgr.empty()) {
            try {
                if(!seq || monoMs()-controlReadAt>=1000) controls(false);
                frame.seq=++seq;
            } catch(...) {
                failure="control_readback_error";
                pending=std::current_exception();
            }
        }
        auto capture=report(b,frame,sample,warming,gap,failure);
        if(captureListener) captureListener(capture);
        if(b.index>=maps.size()) throw std::runtime_error("驱动缓冲索引越界");
        if(sample.queueError) throw std::system_error(sample.queueError,std::generic_category(),"驱动缓冲归还失败");
        if(pending) std::rethrow_exception(pending);
        if(errors>1) throw std::runtime_error("相机连续坏帧");
        if(frame.bgr.empty()) continue;
        frame.session=session;
        frame.metadata=info;
        frame.metadata.update({{"driver_seq",b.sequence},{"bad",bad},{"dropped",dropped}});
        frame.metadata["capture"]=std::move(capture);
        return std::move(frame);
    }
}
} // namespace iv::v4l2_detail

namespace iv {
std::unique_ptr<Source> source_detail::openUvc(const Json& config) {
    return std::make_unique<v4l2_detail::Uvc>(config);
}
} // namespace iv
