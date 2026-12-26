#pragma once
#include <QApplication>
#include <QDir>
#include <QFileInfo>
#include <QMessageBox>
#include <QVariant>

namespace iv {
inline QString exportPath(const QString& name={}) {
    auto home=qApp->property("ivInstallation").toString();
    auto replay=qApp->property("ivReplayRoot").toString();
    QDir folder(!replay.isEmpty()?replay+"/exports":home.isEmpty()?QDir::homePath():home+"/shared/exports");
    return name.isEmpty()?folder.absolutePath():folder.filePath(name);
}

// 允许移动介质。解析 current 等链接后，受管理目录中只向专用导出区写文件。
inline bool canExport(QWidget* parent,const QString& path,bool folder=false) {
    if(path.isEmpty()) return false;
    auto home=qApp->property("ivInstallation").toString();
    auto replay=qApp->property("ivReplayRoot").toString();
    if(home.isEmpty() && replay.isEmpty()) return true;
    auto dest=folder?QDir(path).canonicalPath():QFileInfo(path).absoluteDir().canonicalPath();
    auto under=[&dest](const QString& root){return dest==root || dest.startsWith(root+"/");};
    if(!replay.isEmpty()) {
        if(under(exportPath()) && (folder || !QFileInfo(path).isSymLink())) return true;
        QMessageBox::warning(parent,"无法导出","回放只允许写入独立回放目录下的 exports。");
        return false;
    }
    if(!dest.isEmpty() && (!under(home) || under(exportPath())) &&
       (folder || !QFileInfo(path).isSymLink())) return true;
    QMessageBox::warning(parent,"无法导出","请选择工位导出目录或安装目录之外的可写位置。");
    return false;
}
}
