#pragma once
#include "inspection/station.hpp"
#include <QMainWindow>
namespace iv {
std::unique_ptr<QMainWindow> makeWindow(Station& station);
}
