#pragma once
#include "common/files.hpp"
#include <cerrno>
#include <cstdio>
#include <fcntl.h>
#include <system_error>
#include <unistd.h>

namespace iv {
struct CsvFile {
    fs::path temp;
    std::FILE* file;
    explicit CsvFile(const fs::path& parent)
        :temp(parent/(".export-"+uid()+".tmp")),file(std::fopen(temp.c_str(),"wbxe")) {
        if(!file) throw std::system_error(errno,std::generic_category(),"创建导出临时文件");
    }
    CsvFile(const CsvFile&)=delete;
    ~CsvFile() {
        if(file) std::fclose(file);
        if(!temp.empty()) ::unlink(temp.c_str());
    }
    void write(const std::string& line) {
        const auto size=line.size()-(!line.empty() && line.back()=='\n');
        if(std::fwrite(line.data(),1,size,file)!=size ||
           std::fputs("\r\n",file)==EOF)
            throw std::system_error(errno,std::generic_category(),"写入 CSV");
    }
    void publish(const fs::path& path) {
        if(std::fflush(file)!=0 || ::fsync(::fileno(file))<0)
            throw std::system_error(errno,std::generic_category(),"同步 CSV");
        int code=std::fclose(file);
        file=nullptr;
        if(code!=0) throw std::system_error(errno,std::generic_category(),"关闭 CSV");
        if(::renameat2(AT_FDCWD,temp.c_str(),AT_FDCWD,path.c_str(),RENAME_NOREPLACE)<0) {
            if(errno==EEXIST) throw std::runtime_error("导出目标已存在，请更换文件名");
            throw std::system_error(errno,std::generic_category(),"保存 CSV");
        }
        temp.clear();
        syncDir(path.parent_path());
    }
};
}
