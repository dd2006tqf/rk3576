#include "ui/widgets/widgets.hpp"
#include <QFrame>

namespace iv {
QLabel* label(QString title,const char* role) {
    auto l=new QLabel(title);
    l->setTextFormat(Qt::PlainText);
    l->setObjectName(role);
    return l;
}

QPushButton* button(QString title,const char* role) {
    auto b=new QPushButton(title);
    b->setObjectName(role);
    b->setCursor(Qt::PointingHandCursor);
    return b;
}

QLineEdit* edit(QString hint) {
    auto e=new QLineEdit;
    e->setPlaceholderText(hint);
    e->setClearButtonEnabled(true);
    return e;
}

QVBoxLayout* panel(QString title) {
    auto frame=new QFrame;
    frame->setObjectName("panel");
    auto box=new QVBoxLayout(frame);
    box->setSpacing(10);
    box->setContentsMargins(14,13,14,13);
    if(!title.isEmpty()) box->addWidget(label(title,"title"));
    return box;
}

QHBoxLayout* row(QBoxLayout* box) {
    auto line=new QHBoxLayout;
    line->setSpacing(8);
    box->addLayout(line);
    return line;
}

QTabBar* tabs(QStringList names) {
    auto t=new QTabBar;
    t->setDrawBase(false);
    t->setExpanding(false);
    for(auto& n:names) t->addTab(n);
    return t;
}

QPlainTextEdit* viewer() {
    auto view=new QPlainTextEdit;
    view->setReadOnly(true);
    view->setMinimumSize(0,0);
    return view;
}
} // namespace iv
