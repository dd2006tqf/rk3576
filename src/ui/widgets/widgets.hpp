#pragma once
#include <QBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTabBar>

namespace iv {
QLabel* label(QString title={},const char* role="");
QPushButton* button(QString title,const char* role="");
QLineEdit* edit(QString hint);
QVBoxLayout* panel(QString title={});
QHBoxLayout* row(QBoxLayout* box);
QTabBar* tabs(QStringList names);
QPlainTextEdit* viewer();
} // namespace iv
