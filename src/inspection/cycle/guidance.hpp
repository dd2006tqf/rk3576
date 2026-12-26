#pragma once
#include "common/types.hpp"

namespace iv {
enum class Interruption { None, LightLost, InputChanged, Removed, PresenceLost, SignatureChanged, ImageChanged };
const char* interruptionText(Interruption reason);
// 在检测和暂停预览中使用同一套成像提示。
std::string observationHint(const Observation& ob);
bool needsImageCheck(const Json& quality);
void focusPrompt(Json& quality, const Json& previous, const Frame& frame, int maxGap);
}
