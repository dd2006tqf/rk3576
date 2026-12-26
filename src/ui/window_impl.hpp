#pragma once
#include "ui/window.hpp"
#include <QButtonGroup>
#include <QDateTime>
#include <QStackedWidget>

class QLabel;
class QPushButton;
class QVBoxLayout;

namespace iv {
class Window final:public QMainWindow {
public:
    explicit Window(Station& station);

private:
    Station& station;
    Json config;
    const bool replaying,hasBackgrounds;
    bool applying=false;
    QStackedWidget* pages=new QStackedWidget;
    QButtonGroup* nav=new QButtonGroup(this);
    QLabel *mode,*camera,*green,*notice,*error;
    QPushButton *hint,*pause;
    std::string previousMessage,previousError;

    // 控件和异步回调由各页面持有，跨页操作经主窗口转发。
    class Page:public QWidget {
    protected:
        explicit Page(Window& window);
        Window& host;
        Station& station;
        const Json& config;
        QVBoxLayout* col;
        Reply queued(Reply callback);
        void bindReport(QPushButton* control,Report type,QString name,std::function<Filter()> filter);
        void report(QString message,bool failed=false) {host.report(message,failed);}
        bool isCurrent() const {return host.pages->currentWidget()==this;}
        bool canSaveTrial(const View& v) const {return !host.applying&&v.cameraOk&&!v.busy&&!v.sampling;}
    };

    class LivePage;
    class ConfigPage;
    class HistoryPage;
    class StatsPage;
    class DevicePage;
    LivePage* livePage=nullptr;
    ConfigPage* configPage=nullptr;
    HistoryPage* historyPage=nullptr;
    StatsPage* statsPage=nullptr;
    DevicePage* devicePage=nullptr;
    void addLivePage();
    void addConfigPage();
    void addHistoryPage();
    void addStatsPage();
    void addDevicePage();

    enum PageIndex {Live,Config,History,Stats,Devices};
    void navigate(int index);
    void report(QString message,bool failed=false);
    void tick();
    void refreshLive(const View& v);
    void refreshConfig(const View& v);
    void refreshDevices(const View& v);
    void saveTrial();
    void resetDeviceTrend();
    void openHistory(QDateTime begin,QDateTime end,QString version,int result,QString id={});
    void searchHistory();
    void statistics();
    void events();
};
}
