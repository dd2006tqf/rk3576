#pragma once

namespace iv::signal {
// X1 到位、X2 确认。台架上 X3、X4 应保持空闲。
inline constexpr int inPlace = 1 << 0;
inline constexpr int acknowledge = 1 << 1;
inline constexpr int unusedBenchInputs = (1 << 2) | (1 << 3);

// 继电器 Y1～Y4 的输出位。CAN 写入和现场回读共用同一映射。
inline constexpr int off = 0;
inline constexpr int green = 1 << 0;
inline constexpr int red = 1 << 1;
inline constexpr int yellow = 1 << 2;
inline constexpr int buzzer = 1 << 3;
inline constexpr int redBuzzer = red | buzzer;
inline constexpr int yellowBuzzer = yellow | buzzer;
} // namespace iv::signal
