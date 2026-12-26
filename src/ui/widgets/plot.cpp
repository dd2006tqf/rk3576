#include "ui/widgets/plot.hpp"
#include "ui/widgets/theme.hpp"
#include <QDateTime>
#include <QPainter>
#include <algorithm>

namespace iv {
Plot::Plot(QString units):unit(units) { setMinimumHeight(110); }

void Plot::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(QColor(dim));
    const bool twin=!secondUnit.isEmpty();
    QRect area=rect().adjusted(65,16,twin?-58:-20,-30);
    if(area.isEmpty() || points.empty()) {
        p.drawText(rect(),Qt::AlignCenter,"暂无有效样本");
        return;
    }
    double top=1;
    double right=1;
    int count=0;
    for(auto pt:points) if(pt.y()>=0) {top=std::max(top,pt.y());++count;}
    for(auto pt:secondary) if(pt.y()>=0) {right=std::max(right,pt.y());++count;}
    if(upper>lower && lower>=0) top=std::max(top,upper*1.05);
    if(!count) {
        p.drawText(rect(),Qt::AlignCenter,"暂无有效样本");
        return;
    }
    for(int i=0;i<=2;++i) {
        int y=area.bottom()-area.height()*i/2;
        p.setPen(QColor("#2a4056"));
        p.drawLine(area.left(),y,area.right(),y);
        p.setPen(QColor(dim));
        p.drawText(0,y-10,58,20,Qt::AlignRight|Qt::AlignVCenter,QString::number(top*i/2,'g',4));
        if(twin) {
            p.setPen(QColor(amber));
            p.drawText(area.right()+6,y-10,50,20,Qt::AlignLeft|Qt::AlignVCenter,QString::number(right*i/2,'g',3));
        }
    }
    if(lower>=0 && upper>lower) {
        p.setPen(QPen(QColor(mint),1,Qt::DashLine));
        for(auto limit:{lower,upper}) {
            int y=area.bottom()-int(area.height()*limit/top);
            p.drawLine(area.left(),y,area.right(),y);
        }
    }
    p.setPen(QColor(dim));
    double first=points.front().x(),last=points.back().x();
    auto time=[](double x){return QDateTime::fromMSecsSinceEpoch(qint64(x)).toString("HH:mm:ss");};
    p.drawText(area.left(),height()-6,time(first));
    p.drawText(area.right()-60,height()-6,time(last));
    p.drawText(6,height()-6,unit);
    auto line=[&](const QVector<QPointF>& values,double scale,const char* color){
        p.setPen(QPen(QColor(color),2));
        QPointF prev;
        bool join=false;
        for(auto sample:values) {
            if(sample.y()<0) {join=false;continue;}
            QPointF at(area.left()+area.width()*(sample.x()-first)/std::max(1.,last-first),
                       area.bottom()-area.height()*sample.y()/scale);
            if(join) p.drawLine(prev,at);
            if(!join || values.size()<120) p.drawEllipse(at,2,2);
            prev=at;
            join=true;
        }
    };
    line(points,top,mint);
    if(twin) {
        line(secondary,right,amber);
        p.drawText(area.right()+6,height()-6,secondUnit);
    }
}
} // namespace iv
