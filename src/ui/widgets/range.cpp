#include "ui/widgets/range.hpp"
#include "ui/widgets/widgets.hpp"
#include <QComboBox>

namespace iv {
Range::Range():begin(new QDateTimeEdit),end(new QDateTimeEdit),version(edit("配方版本")) {}

void Range::addTo(QBoxLayout* box) {
    auto line=row(box);
    for(auto d:{begin,end}) {
        d->setDisplayFormat("yyyy-MM-dd HH:mm");
        d->setCalendarPopup(true);
        line->addWidget(label(d==begin?"起始":"截止前","sub"));
        line->addWidget(d);
    }
    line->addWidget(version,1);
    auto shifts=new QComboBox;
    shifts->addItems({"今日","最近 8 小时","最近 7 天","自定义"});
    line->addWidget(shifts);
    auto set=[this,shifts](int i){
        auto now=QDateTime::currentDateTime();
        now.setTime(QTime(now.time().hour(),now.time().minute()));
        auto today=now.date().startOfDay();
        if(i==1) setTimes(now.addSecs(60-8*3600),now.addSecs(60));
        else if(i!=3) setTimes(today.addDays(i==2?-6:0),today.addDays(1));
        shifts->setCurrentIndex(i);
    };
    for(auto d:{begin,end}) QObject::connect(d,&QDateTimeEdit::dateTimeChanged,shifts,[shifts]{shifts->setCurrentIndex(3);});
    QObject::connect(shifts,qOverload<int>(&QComboBox::activated),shifts,set);
    set(0);
}

void Range::setTimes(QDateTime a,QDateTime b) {
    begin->setDateTime(a);
    end->setDateTime(b);
}

Filter Range::filter() const {
    Filter f;
    f.begin=begin->dateTime().toMSecsSinceEpoch();
    f.end=end->dateTime().toMSecsSinceEpoch();
    f.version=version->text().trimmed().toStdString();
    return f;
}
} // namespace iv
