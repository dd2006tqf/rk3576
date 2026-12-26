#pragma once
#include "common/types.hpp"

class QLabel;
class QPlainTextEdit;
class QPushButton;
class QString;

namespace iv {
class Plot;
struct View;

struct DevicePanel {
    DevicePanel();
    void updateDevices(const View& v,const Json& config,bool visible,const QString& greenText);

    QLabel *can,*ro,*light,*camInfo,*network,*alarm,*backendStatus;
    Plot* illumination;
    QPlainTextEdit* log;
    QPushButton *confirm,*diagnose,*refresh;
};
} // namespace iv
