#include "camera/capture/v4l2_detail.hpp"
#include <cstring>

namespace iv::v4l2_detail {
void Uvc::controls(bool apply) {
    // 先关闭自动模式，再写入对应的绝对值。
    const std::pair<const char*,uint32_t> ids[]={
        {"exposure_auto",V4L2_CID_EXPOSURE_AUTO},{"focus_auto",V4L2_CID_FOCUS_AUTO},
        {"white_balance_auto",V4L2_CID_AUTO_WHITE_BALANCE},{"autogain",V4L2_CID_AUTOGAIN},
        {"exposure_absolute",V4L2_CID_EXPOSURE_ABSOLUTE},{"focus_absolute",V4L2_CID_FOCUS_ABSOLUTE},
        {"white_balance_temperature",V4L2_CID_WHITE_BALANCE_TEMPERATURE},
        {"gain",V4L2_CID_GAIN},{"brightness",V4L2_CID_BRIGHTNESS},{"contrast",V4L2_CID_CONTRAST},
        {"backlight_compensation",V4L2_CID_BACKLIGHT_COMPENSATION},
        {"sharpness",V4L2_CID_SHARPNESS},{"power_line_frequency",V4L2_CID_POWER_LINE_FREQUENCY}
    };
    if(apply) {
        size_t applied=0;
        for(auto [key,id]:ids) if(expected.contains(key)) {
            if(!expected.at(key).is_number_integer()) throw std::runtime_error(std::string("相机控制项需整数 ")+key);
            v4l2_control c{id,expected.at(key).get<int>()};
            call(VIDIOC_S_CTRL,&c,std::string("设置 ")+key);
            ++applied;
        }
        if(applied!=expected.size()) throw std::runtime_error("配方中含不支持的相机控制项");
    }
    // Keep the baseline immutable. Check the active overrides on every
    // readback, including the periodic checks between shutter changes.
    auto required=expected;
    if(face.ticks) {
        required["exposure_auto"]=int(V4L2_EXPOSURE_MANUAL);
        required["exposure_absolute"]=face.ticks;
        if(expected.contains("brightness")) required["brightness"]=face.brightness;
    }
    if(face.backlightOff) required["backlight_compensation"]=0;
    Json read=Json::object();
    for(auto [key,id]:ids) {
        v4l2_control c{id,0};
        if(ctl(fd.value,VIDIOC_G_CTRL,&c)==0) read[key]=c.value;
        if((apply || detecting) && required.contains(key) &&
            (!read.contains(key)||read.at(key)!=required.at(key)))
            throw std::runtime_error(std::string("相机回读不符 ")+key);
    }
    if(detecting) {
        for(auto k:{"exposure_auto","autogain","focus_auto","white_balance_auto"}) {
            if(!read.contains(k)) continue;
            // Mode and white balance were checked against the active targets above.
            if(autoPilot && expected.contains(k) &&
               (!std::strcmp(k,"exposure_auto") || !std::strcmp(k,"white_balance_auto"))) continue;
            int manual=std::strcmp(k,"exposure_auto")==0?V4L2_EXPOSURE_MANUAL:0;
            if(read.at(k)!=manual)
                throw std::runtime_error(std::string("检测前请在采集模式锁定自动控制项 ")+k);
        }
    }
    controlReadAt=monoMs();
    info["controls"]=std::move(read);
    info["controls_mono_ms"]=controlReadAt;
}

int Uvc::exposureTime() {
    v4l2_control c{V4L2_CID_EXPOSURE_ABSOLUTE,0};
    call(VIDIOC_G_CTRL,&c,"读取曝光时间");
    return c.value;
}

void Uvc::checkRange(uint32_t id,int value) {
    v4l2_queryctrl range{};
    range.id=id;
    call(VIDIOC_QUERYCTRL,&range,"查询端面测光控制范围");
    // An absolute shutter can be INACTIVE while native AE is enabled.
    const bool toggle=id==V4L2_CID_BACKLIGHT_COMPENSATION && range.type==V4L2_CTRL_TYPE_BOOLEAN;
    if((range.type!=V4L2_CTRL_TYPE_INTEGER && !toggle) ||
       (range.flags&(V4L2_CTRL_FLAG_DISABLED|V4L2_CTRL_FLAG_READ_ONLY)) ||
       range.step<=0 || value<range.minimum || value>range.maximum ||
       (int64_t(value)-range.minimum)%range.step)
        throw std::runtime_error("相机不支持此端面测光设置");
}

void Uvc::writeExposure(uint32_t id,int value) {
    v4l2_control c{id,value};
    const char* what=id==V4L2_CID_EXPOSURE_AUTO?"切换曝光模式":
        id==V4L2_CID_BRIGHTNESS?"设置相机亮度":
        id==V4L2_CID_BACKLIGHT_COMPENSATION?"设置逆光补偿":"设置曝光时间";
    call(VIDIOC_S_CTRL,&c,what);
}

void Uvc::restoreExposure() {
    if(!restorePending) return;
    // Restore the camera's saved manual preset before auto mode makes it
    // inactive. Even a preset failure must not prevent the switch to auto.
    std::exception_ptr failure;
    if(originalTicks) {
        try {
            if(exposureTime()!=*originalTicks) {
                writeExposure(V4L2_CID_EXPOSURE_ABSOLUTE,*originalTicks);
                if(exposureTime()!=*originalTicks) throw std::runtime_error("恢复曝光时间回读不符");
            }
        } catch(...) { failure=std::current_exception(); }
    }
    // A failed write may already have taken effect. Check each configured
    // control independently so one failure cannot strand the other overrides.
    auto restore=[&](uint32_t id,const char* key) {
        if(!expected.contains(key)) return;
        try {
            const auto value=expected.at(key).get<int>();
            v4l2_control c{id,0};
            if(ctl(fd.value,VIDIOC_G_CTRL,&c)<0 || c.value!=value) writeExposure(id,value);
        } catch(...) {if(!failure) failure=std::current_exception();}
    };
    restore(V4L2_CID_EXPOSURE_AUTO,"exposure_auto");
    restore(V4L2_CID_BRIGHTNESS,"brightness");
    restore(V4L2_CID_BACKLIGHT_COMPENSATION,"backlight_compensation");
    face={};
    controls(false);
    restorePending=false;
    originalTicks.reset();
    if(failure) std::rethrow_exception(failure);
}

bool Uvc::setFaceExposure(FaceSetting target) {
    if(!faceEnabled) return false;
    if(target==FaceSetting{}) {restoreExposure();return true;}
    if(target==face) return true;
    // Switching between native AE and manual must also restore the saved
    // manual preset, baseline brightness and baseline backlight setting.
    if(target.backlightOff!=face.backlightOff) restoreExposure();
    try {
        if(target.backlightOff) {
            if(target.ticks || target.brightness || !expected.contains("backlight_compensation"))
                throw std::runtime_error("配方不支持关闭逆光补偿");
            checkRange(V4L2_CID_BACKLIGHT_COMPENSATION,0);
            restorePending=true;
            writeExposure(V4L2_CID_BACKLIGHT_COMPENSATION,0);
        } else {
            if(target.ticks<50 || target.ticks>2250 || target.brightness<0 || target.brightness>64 ||
               expected.value("brightness",0)!=0 || (target.brightness && !expected.contains("brightness")))
                throw std::runtime_error("端面曝光或亮度超出试运行范围");
            checkRange(V4L2_CID_EXPOSURE_ABSOLUTE,target.ticks);
            if(target.brightness!=face.brightness) checkRange(V4L2_CID_BRIGHTNESS,target.brightness);
            if(!face.ticks) {
                restorePending=true;
                writeExposure(V4L2_CID_EXPOSURE_AUTO,V4L2_EXPOSURE_MANUAL);
                originalTicks=exposureTime();
            }
            if(target.ticks!=(face.ticks?face.ticks:*originalTicks))
                writeExposure(V4L2_CID_EXPOSURE_ABSOLUTE,target.ticks);
            if(target.brightness!=face.brightness)
                writeExposure(V4L2_CID_BRIGHTNESS,target.brightness);
        }
        face=target;
        controls(false);
        info.erase("face_exposure_error");
        return true;
    } catch(const std::runtime_error& e) {
        restoreExposure();
        info["face_exposure_error"]=e.what();
        return false;
    }
}
} // namespace iv::v4l2_detail
