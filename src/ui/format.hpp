#pragma once
#include "common/types.hpp"
#include <QString>

namespace iv {
QString str(const std::string& s);
QString jsonText(const Json& j);
const Json& field(const Json& j,const char* k);
QString val(const Json& j,const char* k,QString missing="—");
QString stamp(const Json& j,const char* k);
QString hexMask(const Json& j,const char* k);

QString backendText(const Json& b);
QString backendInfo(const Json& b);
QString specReason(const QString& code,const Json& quality=Json::object());
QString specSummary(const Json& quality);
QString backgroundTitle(const QString& id);
} // namespace iv
