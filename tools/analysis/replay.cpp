#include "common/files.hpp"
#include "camera/source.hpp"
#include "common/config.hpp"
#include "inspection/cycle/cycle.hpp"
#include "inspection/engine/engine.hpp"
#include "outputs.hpp"
#include <algorithm>
#include <cerrno>
#include <iostream>
#include <cstdio>
#include <fcntl.h>

namespace {
using namespace iv;

// PC 可解码录像时先逐帧导出，板端只需要 imgcodecs。时标来自原视频或独立时间表。
void exportFrames(const fs::path& input,const fs::path& out,const fs::path& times) {
    std::vector<int64_t> offsets;
    if(!times.empty()) {
        auto rows=readJson(times);
        if(!rows.is_array() || rows.empty()) throw std::invalid_argument("时标文件应为毫秒整数数组");
        for(const auto& value:rows) {
            if(!value.is_number_integer() || value<0 || value>INT64_MAX/2)
                throw std::invalid_argument("无效回放时标");
            offsets.push_back(value.get<int64_t>());
        }
    }
    if(out.filename().empty() || fs::exists(fs::symlink_status(out)))
        throw std::invalid_argument("请选择新的帧序列目录");
    auto source=openRecorded(input,std::move(offsets));
    auto stage=out.parent_path()/(".recording-"+uid());
    if(!fs::create_directories(stage)) throw std::runtime_error("创建序列目录失败");
    try {
        std::string hashes;
        cv::Size size;
        uint64_t count=0;
        int64_t last=0;
        while(auto f=source->next(0)) {
            if(!count) size=f->bgr.size();
            if(f->bgr.size()!=size) throw std::runtime_error("录像中途发生分辨率切换");
            last=f->metadata.at("offset_ms").get<int64_t>();
            auto name=std::to_string(++count);
            name=std::string(12-std::min<size_t>(12,name.size()),'0')+name;
            auto file=stage/(name+".png");
            writePng(file,f->bgr);
            Json meta={{"session",f->session},{"frame_id",count},{"mono_ms",last},{"sha256",fileHash(file)}};
            auto text=meta.dump()+"\n";
            writeAtomic(stage/(name+".json"),text);
            hashes+=sha256(text);
        }
        if(!count) throw std::runtime_error("没有可导出的回放帧");
        Json summary={{"format","iv-timed-frames-v1"},{"frames",count},{"width",size.width},{"height",size.height},
                      {"duration_ms",last},{"metadata_sha256",sha256(hashes)}};
        writeAtomic(stage/"sequence.json",summary.dump(2)+"\n");
        if(::renameat2(AT_FDCWD,stage.c_str(),AT_FDCWD,out.c_str(),RENAME_NOREPLACE)<0)
            throw std::system_error(errno,std::generic_category(),"发布回放帧序列");
        syncDir(out.parent_path());
        std::cout<<summary.dump()<<'\n';
    } catch(...) {
        std::error_code ignored;
        fs::remove_all(stage,ignored);
        throw;
    }
}
}

int main(int argc,char** argv) try {
    using namespace iv;
    fs::path cfgFile="config/station.json",input,out,times;
    bool single=false,frames=false;
    for(int i=1;i<argc;++i) {
        std::string key=argv[i];
        if(key=="--help") {
            std::cout<<"iv_replay --input 录像或图像目录 [--config 配方] [--single] [--out 结果目录]\n"
                         "iv_replay --export-frames --input 录像或带时标序列 --out 新目录 [--offsets 毫秒数组.json]\n"
                         "导出模式不加载工位或模型。板端可使用 iv_station --replay 序列目录 --replay-root 新目录。\n";
            return 0;
        }
        if(key=="--export-frames"){frames=true;continue;}
        if(key=="--single"){single=true;continue;}
        if(++i>=argc) throw std::invalid_argument("缺参数 "+key);
        if(key=="--config") cfgFile=argv[i];
        else if(key=="--offsets") times=argv[i];
        else if(key=="--input") input=argv[i];
        else if(key=="--out") out=argv[i];
        else throw std::invalid_argument("未知选项 "+key);
    }
    if(input.empty()) throw std::invalid_argument("请指定 --input 图片、目录或录像");
    if(frames) {
        if(single || out.empty()) throw std::invalid_argument("导出序列需要 --out 且不能指定 --single");
        exportFrames(input,out,times);
        return 0;
    }
    if(!times.empty()) throw std::invalid_argument("--offsets 仅供 --export-frames 使用");
    if(out.empty()) out=fs::path("runs")/uid();
    auto cfg=readJson(cfgFile);
    checkConfig(cfg);
    // 离线复放不创建现场数据库或设备实例。
    cfg["profile"]="vision";
    Engine engine(cfg);
    Cycle gate(cfg.at("gate"));
    auto source=openSource(cfg,input);
    if(!fs::create_directories(out)) throw std::runtime_error("回放需新的输出目录");
    writeAtomic(out/"recipe.json",cfg.dump(2));
    while(auto f=source->next(1000)) {
        if(single) engine.reset();
        auto ob=engine.observe(f->bgr);
        auto action=single?Cycle::Lock:gate.advance(*f,ob,{});
        Json log={{"seq",f->seq},{"frame",f->metadata},{"quality",ob.quality},{"state",int(gate.state())}};
        if(action==Cycle::Lock || action==Cycle::Review) {
            if(action==Cycle::Review) {
                ob.good=false;
                if(ob.reason.empty()) ob.reason="稳定帧不足";
            }
            auto r=engine.inspect(f->bgr,ob);
            fs::path dir=out/std::to_string(f->seq);
            saveOutputs(dir,f->bgr,r,log);
            gate.reset(f->mono);
        }
        std::cout<<log.dump()<<'\n';
    }
    return 0;
} catch(const std::exception& e) {std::cerr<<e.what()<<'\n';return 1;}
