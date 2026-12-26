#pragma once
#include <QVector>
#include <QWidget>

namespace iv {
class Plot final:public QWidget {
public:
    explicit Plot(QString units);
    QVector<QPointF> points,secondary;
    QString unit,secondUnit;
    double lower=-1,upper=-1;

private:
    void paintEvent(QPaintEvent*) override;
};
} // namespace iv
