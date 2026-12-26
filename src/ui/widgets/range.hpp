#pragma once
#include "storage/report.hpp"
#include <QDateTimeEdit>
#include <QLineEdit>

class QBoxLayout;

namespace iv {
struct Range {
    QDateTimeEdit *begin,*end;
    QLineEdit* version;

    Range();
    void addTo(QBoxLayout* box);
    void setTimes(QDateTime a,QDateTime b);
    Filter filter() const;
};
} // namespace iv
