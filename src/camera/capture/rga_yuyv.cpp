#include "camera/capture/rga_yuyv.hpp"
#ifdef IV_WITH_RGA
#include <im2d.h>
#include <QLibrary>
#include <linux/dma-buf.h>
#include <opencv2/imgproc.hpp>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <cerrno>
#include <system_error>
#endif

namespace iv {
#ifdef IV_WITH_RGA
namespace {
// IM2D C entry points let a deployment without a compatible librga use the CPU path.
template<class F> F symbol(QLibrary& lib,const char* name) {
    auto entry=lib.resolve(name);
    if(!entry) throw std::runtime_error(std::string("rga_missing_")+name);
    return reinterpret_cast<F>(entry);
}
int control(int fd,unsigned long request,void* arg) {
    int rc;
    do {rc=::ioctl(fd,request,arg);} while(rc<0 && (errno==EINTR || errno==EAGAIN));
    return rc;
}
void accessCpu(int fd,uint64_t flags) {
    dma_buf_sync cmd{};
    cmd.flags=flags|DMA_BUF_SYNC_READ;
    if(control(fd,DMA_BUF_IOCTL_SYNC,&cmd)<0)
        throw std::system_error(errno,std::generic_category(),"DMA_BUF_IOCTL_SYNC");
}
}

struct RgaYuyv::Impl {
    QLibrary library{QStringLiteral("librga.so")};
    using FromFd=rga_buffer_handle_t(*)(int,im_handle_param_t*);
    using FromPointer=rga_buffer_handle_t(*)(void*,im_handle_param_t*);
    FromFd importFd;
    FromPointer importPointer;
    decltype(&releasebuffer_handle) release;
    decltype(&wrapbuffer_handle_t) wrap;
    decltype(&imcheck_t) check;
    decltype(&imcvtcolor_t) convert;
    struct Input {
        int fd=-1;
        rga_buffer_handle_t handle=0;
        rga_buffer_t source{};
    };
    std::vector<Input> inputs;
    Impl() {
        if(!library.load()) {
            library.setFileName(QStringLiteral("librga.so.2"));
            if(!library.load()) throw std::runtime_error("rga_library_unavailable");
        }
        importFd=symbol<FromFd>(library,"importbuffer_fd");
        importPointer=symbol<FromPointer>(library,"importbuffer_virtualaddr");
        release=symbol<decltype(release)>(library,"releasebuffer_handle");
        wrap=symbol<decltype(wrap)>(library,"wrapbuffer_handle_t");
        check=symbol<decltype(check)>(library,"imcheck_t");
        convert=symbol<decltype(convert)>(library,"imcvtcolor_t");
    }
    ~Impl() {
        for(auto& item:inputs) {
            if(item.handle) release(item.handle);
            if(item.fd>=0) ::close(item.fd);
        }
    }
};

RgaYuyv::RgaYuyv(int camera,const v4l2_pix_format& fmt,const std::vector<size_t>& lengths,Json& report)
    :impl(std::make_unique<Impl>()) {
    if(fmt.pixelformat!=V4L2_PIX_FMT_YUYV || fmt.bytesperline%2 || fmt.width%2 ||
       fmt.bytesperline<fmt.width*2 || uint64_t(fmt.height)*fmt.bytesperline>fmt.sizeimage ||
       fmt.field!=V4L2_FIELD_NONE)
        throw std::runtime_error("rga_unsupported_yuyv_layout");
    // 与 OpenCV YUY2 基线使用同一色彩范围。明确的其他矩阵或全范围不送入此转换器。
    if(fmt.quantization==V4L2_QUANTIZATION_FULL_RANGE ||
       (fmt.quantization==V4L2_QUANTIZATION_DEFAULT && fmt.colorspace==V4L2_COLORSPACE_JPEG) ||
       (fmt.ycbcr_enc!=V4L2_YCBCR_ENC_601 && (fmt.ycbcr_enc!=V4L2_YCBCR_ENC_DEFAULT ||
        (fmt.colorspace!=V4L2_COLORSPACE_SMPTE170M && fmt.colorspace!=V4L2_COLORSPACE_SRGB))))
        throw std::runtime_error("rga_requires_bt601_limited");
    im_handle_param_t input{fmt.bytesperline/2,fmt.height,RK_FORMAT_YUYV_422};
    impl->inputs.resize(lengths.size());
    for(unsigned i=0;i<lengths.size();++i) {
        if(lengths[i]<fmt.sizeimage) throw std::runtime_error("rga_short_mapping");
        auto& item=impl->inputs[i];
        v4l2_exportbuffer request{};
        request.type=V4L2_BUF_TYPE_VIDEO_CAPTURE;
        request.index=i;
        request.plane=0;
        request.flags=O_CLOEXEC;
        int rc=control(camera,VIDIOC_EXPBUF,&request);
        int error=rc<0?errno:0;
        if(rc==0) item.fd=request.fd;
        report["exports"].push_back({{"index",i},{"length",lengths[i]},{"rc",rc},{"errno",error}});
        if(rc<0) throw std::system_error(error,std::generic_category(),"VIDIOC_EXPBUF");
        item.handle=impl->importFd(item.fd,&input);
        if(!item.handle) throw std::runtime_error("rga_import_input_failed");
        item.source=impl->wrap(item.handle,fmt.width,fmt.height,input.width,input.height,RK_FORMAT_YUYV_422);
    }
}

cv::Mat RgaYuyv::convert(unsigned index,const cv::Mat& view,cv::Mat* pairedCpu) {
    const auto& in=impl->inputs.at(index);
    cv::Mat bgr(view.rows,view.cols,CV_8UC3);
    im_handle_param_t out{uint32_t(view.cols),uint32_t(view.rows),RK_FORMAT_BGR_888};
    auto handle=impl->importPointer(bgr.data,&out);
    if(!handle) throw std::runtime_error("rga_import_bgr_failed");
    auto dest=impl->wrap(handle,view.cols,view.rows,view.cols,view.rows,RK_FORMAT_BGR_888);
    auto status=impl->check(in.source,dest,{},{},{},{},0);
    bool supported=status==IM_STATUS_NOERROR;
    if(supported) status=impl->convert(in.source,dest,RK_FORMAT_YUYV_422,RK_FORMAT_BGR_888,
                                      IM_YUV_TO_RGB_BT601_LIMIT,1);
    impl->release(handle);
    if(!supported || status!=IM_STATUS_SUCCESS)
        throw std::runtime_error(std::string(supported?"rga_convert_":"rga_imcheck_")+std::to_string(int(status)));
    if(pairedCpu) {
        accessCpu(in.fd,DMA_BUF_SYNC_START);
        try {cv::cvtColor(view,*pairedCpu,cv::COLOR_YUV2BGR_YUY2);}
        catch(...) {accessCpu(in.fd,DMA_BUF_SYNC_END);throw;}
        accessCpu(in.fd,DMA_BUF_SYNC_END);
    }
    return bgr;
}
#else
struct RgaYuyv::Impl {};
RgaYuyv::RgaYuyv(int,const v4l2_pix_format&,const std::vector<size_t>&,Json&) {
    throw std::runtime_error("rga_not_built");
}
cv::Mat RgaYuyv::convert(unsigned,const cv::Mat&,cv::Mat*) {
    throw std::logic_error("rga_not_built");
}
#endif
RgaYuyv::~RgaYuyv()=default;
} // namespace iv
