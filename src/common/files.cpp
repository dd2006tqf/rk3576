#include "common/files.hpp"
#include "common/hash.hpp"
#include <QFile>
#include <QUuid>
#include <opencv2/imgcodecs.hpp>
#include <cerrno>
#include <fcntl.h>
#include <fstream>
#include <unistd.h>

namespace iv {
std::string uid() {
    return QUuid::createUuid().toString(QUuid::Id128).toStdString();
}
std::string sha256(const std::string& data) {
    QCryptographicHash hash(QCryptographicHash::Sha256);
    appendHash(hash,data);
    return hash.result().toHex().toStdString();
}
std::string fileHash(const fs::path& path) {
    QFile file(QString::fromStdString(path.string()));
    QCryptographicHash hash(QCryptographicHash::Sha256);
    if (!file.open(QIODevice::ReadOnly) || !hash.addData(&file))
        throw std::runtime_error("无法计算文件摘要 " + path.string());
    return hash.result().toHex().toStdString();
}
Json readJson(const fs::path& path) {
    std::ifstream in(path);
    if (!in) throw std::runtime_error("无法打开 " + path.string());
    try { return Json::parse(in); }
    catch (const Json::exception& e) { throw std::runtime_error(path.string()+" "+e.what()); }
}

void syncDir(const fs::path& path) {
    int fd=::open(path.empty()?".":path.c_str(),O_RDONLY|O_DIRECTORY|O_CLOEXEC);
    if (fd<0) throw std::system_error(errno,std::generic_category(),path.string());
    int rc=::fsync(fd), err=errno;
    ::close(fd);
    if (rc<0) throw std::system_error(err,std::generic_category(),"同步目录 "+path.string());
}

static void persist(const fs::path& path, const void* bytes, size_t size) {
    auto parent=path.parent_path();
    if (!parent.empty() && fs::create_directories(parent)) syncDir(parent.parent_path());
    auto temp=path.string()+"."+uid()+".tmp";
    int fd=::open(temp.c_str(),O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC,0640);
    if (fd<0) throw std::system_error(errno,std::generic_category(),temp);
    try {
        auto* p=static_cast<const char*>(bytes);
        while (size) {
            auto n=::write(fd,p,size);
            if (n<0 && errno==EINTR) continue;
            if (n<=0) throw std::system_error(errno,std::generic_category(),temp);
            p+=n;
            size-=n;
        }
        if (::fsync(fd)<0) throw std::system_error(errno,std::generic_category(),temp);
        int rc=::close(fd);
        fd=-1;
        if (rc<0) throw std::system_error(errno,std::generic_category(),temp);
        fs::rename(temp,path);
        syncDir(parent);
    } catch (...) {
        if (fd>=0) ::close(fd);
        ::unlink(temp.c_str());
        throw;
    }
}
void writeAtomic(const fs::path& path, const std::string& bytes) {
    persist(path,bytes.data(),bytes.size());
}
void writePng(const fs::path& path, const cv::Mat& bgr) {
    std::vector<unsigned char> bytes;
    if (!cv::imencode(".png",bgr,bytes,{cv::IMWRITE_PNG_COMPRESSION,2}))
        throw std::runtime_error("无法编码 "+path.string());
    persist(path,bytes.data(),bytes.size());
}
} // namespace iv
