#include "ui/widgets/theme.hpp"
#include <QPainter>
#include <QWidget>

namespace iv {
QIcon symbol(int page,QColor color) {
    QPixmap pix(48,48);
    pix.fill(Qt::transparent);
    QPainter p(&pix);
    p.setRenderHint(QPainter::Antialiasing);
    p.scale(2,2);
    p.setPen(QPen(color,1.8,Qt::SolidLine,Qt::RoundCap,Qt::RoundJoin));
    if(page==0) {
        for(int i=0;i<4;++i) {
            p.drawLine(3,8,3,3);
            p.drawLine(3,3,8,3);
            p.translate(24,0);
            p.rotate(90);
        }
        p.drawEllipse(QPoint(12,12),5,5);
        p.drawPoint(12,12);
    } else if(page==1) {
        for(int i=0;i<3;++i) {
            int y=5+7*i,x=i==1?16:8;
            p.drawLine(3,y,x-3,y);
            p.drawLine(x+3,y,21,y);
            p.drawEllipse(QPoint(x,y),2,2);
        }
    } else if(page==2) {
        p.drawEllipse(QPoint(12,12),9,9);
        p.drawLine(12,7,12,12); p.drawLine(12,12,16,14);
    } else if(page==3) {
        p.drawLine(3,21,21,21);
        for(int i=0;i<3;++i) p.drawRect(4+i*7,12-i*4,3,5+i*4);
    } else if(page==4) {
        p.drawRoundedRect(QRectF(5,5,14,14),2,2);
        p.drawRect(9,9,6,6);
        for(int i:{9,15}) {
            p.drawLine(2,i,5,i); p.drawLine(19,i,22,i);
            p.drawLine(i,2,i,5); p.drawLine(i,19,i,22);
        }
    } else if(page==5) {
        p.drawLine(4,12,10,18); p.drawLine(10,18,20,6);
    } else if(page==6) {
        p.drawLine(5,5,19,19); p.drawLine(5,19,19,5);
    } else {
        p.drawEllipse(QPoint(12,12),9,9);
        p.drawLine(12,7,12,13); p.drawPoint(12,17);
    }
    return QIcon(pix);
}

void tint(QWidget* w,const char* color) {
    QString style=QString("color:%1;").arg(color);
    if(w->styleSheet()!=style) w->setStyleSheet(style);
}

const char theme[]=R"(
QWidget {font-size:14px;color:#deebf7;selection-color:#06171a;selection-background-color:#70dccc;}
QMainWindow, QDialog, QMenu, QAbstractItemView, QCalendarWidget {background:#0c141f;}
QFrame#panel {background:#131f2e;border:1px solid #26374a;border-radius:10px;}
QLabel#title {font-size:16px;font-weight:600;}
QLabel#brand {font-size:19px;font-weight:bold;letter-spacing:1px;}
QLabel#sub {color:#90a7bf;font-size:13px;}
QLabel#result {font-size:32px;font-weight:bold;}
QPushButton {background:#203348;border:1px solid #32495f;border-radius:6px;padding:8px 12px;font-weight:500;}
QPushButton#nav {background:transparent;border:none;color:#a1b7cc;padding:10px 14px;font-size:15px;}
QPushButton:hover,QPushButton#nav:hover {background:#2c435a;}
QPushButton#nav:checked {background:#163b40;color:#70e0c8;}
QPushButton#primary {background:#4ddbc1;color:#06201f;border-color:#4ddbc1;font-weight:bold;}
QPushButton#primary:hover {background:#88efd9;}
QPushButton:pressed,QPushButton#primary:pressed {background:#377976;}
QPushButton:disabled,QPushButton#primary:disabled {background:#1a2635;color:#66788a;border-color:#29394b;}
QLineEdit,QPlainTextEdit,QDateTimeEdit,QComboBox,QTableView {
 background:#0c1623;border:1px solid #2a4056;border-radius:6px;padding:6px;gridline-color:#223448;}
QLineEdit:focus,QPlainTextEdit:focus,QDateTimeEdit:focus,QComboBox:focus {border-color:#4ddbc1;}
QHeaderView::section {background:#192b3e;color:#acc1d4;border:none;padding:9px 5px;}
QTableView {selection-background-color:#164843;selection-color:white;alternate-background-color:#111f2e;}
QTabBar::tab {background:#17283b;color:#90a7bf;padding:8px 10px;border-bottom:2px solid #223547;}
QTabBar::tab:selected {color:#62e1c7;border-color:#4ddbc1;background:#183239;}
QTabBar::tab:disabled {color:#586c80;}
QToolTip {background:#203348;color:white;border:1px solid #39536a;padding:4px;}
QSplitter::handle {background:#283c50;}
)";
} // namespace iv
