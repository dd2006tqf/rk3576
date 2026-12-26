#include "camera/capture/v4l2_detail.hpp"
#include <climits>
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>

namespace iv::v4l2_detail {
namespace {
template<typename T> Json measured(const std::optional<T>& x) {
    return x?Json(*x):Json(nullptr);
}
} // namespace

// This view borrows the mapped input. The receiver must consume or clone
// it while the driver buffer is still leased.
cv::Mat Uvc::inputView(const v4l2_buffer& b,bool warming,Capture& sample) const {
    const auto& m=maps[b.index];
    const size_t used=b.bytesused;
    auto reject=[&](const char* why) { sample.reason=why; return cv::Mat(); };
    if(b.flags&V4L2_BUF_FLAG_ERROR) return reject("driver_error");
    if(!used || used>m.length || used>fmt.sizeimage || used>INT_MAX) return reject("invalid_bytesused");
    int w=int(fmt.width), h=int(fmt.height);
    if(fmt.pixelformat==V4L2_PIX_FMT_MJPEG) {
        auto data=static_cast<unsigned char*>(m.data);
        size_t end=used;
        while(end>=4 && (data[end-2]!=0xff || data[end-1]!=0xd9)) --end;
        if(end<4 || data[0]!=0xff || data[1]!=0xd8) return reject("invalid_mjpg");
        sample.validBytes=end;
        sample.padding=used-end;
        if(warming) return {};
        sample.path=receiver?"copy_async_mjpg_imdecode":"mmap_mjpg_imdecode";
        return cv::Mat(1,int(end),CV_8U,m.data);
    } else {
        const size_t row=size_t(w)*2,stride=fmt.bytesperline;
        if(w%2 || stride<row || used<row || size_t(h-1)>(used-row)/stride)
            return reject("invalid_yuyv_layout");
        sample.validBytes=row*h;
        sample.rowPadding=stride-row;
        sample.padding=used-row*h;
        if(warming) return {};
        sample.path=receiver?"copy_async_yuyv_cvtcolor":"mmap_yuyv_cvtcolor";
        return cv::Mat(h,w,CV_8UC2,m.data,stride);
    }
}

cv::Mat Uvc::decode(const cv::Mat& view,Capture& sample) const {
    cv::Mat bgr;
    if(fmt.pixelformat==V4L2_PIX_FMT_MJPEG) {
        Timer timer{sample.decode};
        bgr=cv::imdecode(view,cv::IMREAD_COLOR|cv::IMREAD_IGNORE_ORIENTATION);
    } else {
        Timer timer{sample.csc};
        cv::cvtColor(view,bgr,cv::COLOR_YUV2BGR_YUY2);
    }
    if(bgr.empty()) {sample.reason="empty_bgr";return {};}
    sample.output=bgr.total()*bgr.elemSize();
    if(bgr.size()!=cv::Size(int(fmt.width),int(fmt.height))) {
        sample.reason="wrong_bgr_size";
        return {};
    }
    return bgr;
}

std::optional<uint32_t> Uvc::gapFor(uint32_t sequence) {
    std::optional<uint32_t> gap;
    if(last) {
        uint32_t delta=sequence-*last;
        if(delta && delta<0x80000000u) {
            gap=delta-1;
            dropped+=*gap;
        }
    }
    last=sequence;
    return gap;
}

Json Uvc::report(const v4l2_buffer& b,const Frame& frame,const Capture& sample,
                 bool warming,const std::optional<uint32_t>& gap,const char* failure) {
    arrivals.push_back(sample.dequeued);
    while(arrivals.size()>2 && sample.dequeued-arrivals[1]>=std::chrono::seconds(1))
        arrivals.pop_front();
    double seconds=std::chrono::duration<double>(arrivals.back()-arrivals.front()).count();
    Json rate=seconds>0 ? Json((arrivals.size()-1)/seconds) : Json(nullptr);
    // 仅统计本采集路径中的应用显式复制。视图无复制，解码及转色输出独立计量。
    const char* status=failure?"error":sample.reason?"bad_frame":warming?"warmup":"ok";
    auto reason=failure?failure:sample.reason;
    Json badFrame=sample.reason?Json(true):warming?Json(nullptr):Json(false);
    if(failure && !sample.reason && frame.bgr.empty()) badFrame=nullptr;
    Json row={{"session_id",session},{"frame_id",frame.seq?Json(frame.seq):Json(nullptr)},
              {"capture_seq",++dequeues},{"driver_seq",b.sequence},{"status",status},{"warmup",warming},
              {"mono_ms",frame.mono},{"utc_ms",frame.utc},{"fourcc",info.at("format")},
              {"width",fmt.width},{"height",fmt.height},{"bytesperline",fmt.bytesperline},
              {"bytesused",b.bytesused},{"valid_input_bytes",measured(sample.validBytes)},
              {"row_padding_bytes",measured(sample.rowPadding)},{"padding_bytes",measured(sample.padding)},
              {"seq_gap",measured(gap)},{"bad_frame",badFrame},{"preview_skipped",nullptr},
              {"bad",bad},{"dropped",dropped},{"dq_to_q_ms",measured(sample.held)},
              {"decode_ms",measured(sample.decode)},{"csc_ms",measured(sample.csc)},
              {"copy_calls",sample.copied?1:0},{"copy_bytes",sample.copied},{"transform_out_bytes",measured(sample.output)},
              {"path",sample.path},{"fallback_reason",reason?Json(reason):Json(nullptr)},
              {"actual_fps",info.at("actual_fps")},{"dequeue_fps",rate}};
    if(!reason && !fallback.empty()) row["fallback_reason"]=fallback;
    if(sample.queueError) row["qbuf_errno"]=sample.queueError;
    return row;
}
} // namespace iv::v4l2_detail
