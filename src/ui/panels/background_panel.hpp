#pragma once
#include "common/types.hpp"

class QComboBox;
class QLabel;
class QProgressBar;
class QPushButton;
class QString;
class QVBoxLayout;

namespace iv {
class Picture;
struct View;

// Pixel benches only expose the empty-table controls, never the recipe editor.
struct BackgroundPanel {
    BackgroundPanel(QVBoxLayout* col,Picture* preview,const Json& config);
    void update(const View& v,bool pending);
    void result(const QString& message,bool failed);

    QComboBox* target;
    QPushButton *learn,*activate,*restore;
    bool learning=false;

private:
    static QString blocker(const View& v);
    QLabel *current,*state,*help,*feedback;
    QProgressBar* progress;
    bool initialized=false;
};
} // namespace iv
