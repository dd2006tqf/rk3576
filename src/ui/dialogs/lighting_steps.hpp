#pragma once
#include "common/types.hpp"

class QWidget;
namespace iv {
class Station;
void openLightingSteps(Station& station,std::shared_ptr<const Frame> reference,
                       Json metadata,Json recipe,QWidget* parent);
}
