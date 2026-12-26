#pragma once
#include "common/types.hpp"
#include <QWidget>

class QComboBox;
class QLabel;
class QTableWidget;

namespace iv {
class Plot;

class ResourceTrends final : public QWidget {
public:
    ResourceTrends();
    void load(const Json& timeline);

private:
    void redraw();
    QComboBox* metric;
    Plot* plot;
    QLabel* summary;
    Json rows;
};

class FaultHistory final : public QWidget {
public:
    FaultHistory();
    void load(const Json& timeline);

private:
    void showClip(int index);
    QComboBox* select;
    QTableWidget* table;
    QLabel* description;
    Json clips;
};
} // namespace iv
