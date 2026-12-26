#include "ui/window.hpp"
#include "app/installed.hpp"
#include "app/preflight.hpp"
#include <QApplication>
#include <QCommandLineParser>
#include <QTimer>
#include <QVariant>
#include <csignal>
#include <iostream>

namespace {
volatile std::sig_atomic_t exiting=0;
void requestStop(int) {exiting=1;}
}

int main(int argc,char** argv) try {
    std::signal(SIGINT,requestStop);
    std::signal(SIGTERM,requestStop);
    if(argc==3 && std::string(argv[1])=="--preflight") {
        QCoreApplication offline(argc,argv);
        std::cout<<iv::preflight(argv[2]).dump()<<'\n';
        return 0;
    }
    QApplication app(argc,argv);
    QCoreApplication::setApplicationName("iv_station");
    QCommandLineParser parser;
    parser.setApplicationDescription("RK3576 工业视觉质检工作台");
    parser.addHelpOption();
    QCommandLineOption config("config","工位配方路径","path","config/station.json");
    QCommandLineOption replay("replay","按原始时标回放本地图片序列或录像，不启用现场设备","input");
    QCommandLineOption replayRoot("replay-root","回放专用新目录，重启时沿用同一目录","dir");
    QCommandLineOption repeat("replay-count","顺序重放的总轮数，每轮重建会话并重新清台","count","1");
    parser.addOption(config);
    parser.addOption(replay);
    parser.addOption(replayRoot);
    parser.addOption(repeat);
    parser.process(app);
    const auto path=parser.value(config).toStdString();
    iv::Playback playback{parser.value(replay).toStdString(),parser.value(replayRoot).toStdString()};
    std::unique_ptr<iv::Installed> installed;
    if(parser.isSet(replay) || parser.isSet(replayRoot) || parser.isSet(repeat)) {
        if(playback.input.empty() || playback.root.empty())
            throw std::invalid_argument("必须同时提供 --replay 和 --replay-root");
        bool ok=false;
        playback.count=parser.value(repeat).toUInt(&ok);
        if(!ok || !playback.count) throw std::invalid_argument("--replay-count 需要正整数");
        QCoreApplication::setApplicationName("iv_station_replay");
    } else installed=std::make_unique<iv::Installed>(path);
    try {
        auto station=installed?std::make_unique<iv::Station>(installed->recipe(),installed->identity()):
            std::make_unique<iv::Station>(path,iv::Json::object(),playback);
        if(!installed) {
            auto isolated=iv::runtime(station->config());
            iv::fs::create_directories(isolated/"exports");
            app.setProperty("ivReplayRoot",QString::fromStdString(isolated.string()));
        }
        auto window=iv::makeWindow(*station);
        QTimer tick;
        QObject::connect(&tick,&QTimer::timeout,&app,[&]{
            station->uiPulse();
            if(exiting) app.quit();
        });
        tick.start(200);
        window->show();
        if(installed) installed->started();
        int status=app.exec();
        tick.stop();
        // 先结束后台回调，再释放回调目标。
        station.reset();
        window.reset();
        if(installed) installed->stopped(status);
        return status;
    } catch(const std::exception& e) {
        if(installed) installed->failed(e.what());
        throw;
    }
} catch(const std::exception& e) {
    std::cerr<<"工位启动失败 "<<e.what()<<'\n';
    return 1;
}
