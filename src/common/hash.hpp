#pragma once
#include <QByteArray>
#include <QCryptographicHash>
#include <algorithm>
#include <string_view>

namespace iv {
// Qt 5 的单次输入长度为 int，按块读取并兼容 Qt 6 的视图接口。
inline void appendHash(QCryptographicHash& hash,std::string_view bytes) {
    constexpr size_t chunk=1024*1024;
    while(!bytes.empty()) {
        const auto length=std::min(chunk,bytes.size());
        hash.addData(QByteArray::fromRawData(bytes.data(),static_cast<int>(length)));
        bytes.remove_prefix(length);
    }
}
} // namespace iv
