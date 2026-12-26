#pragma once
#include <QColor>
#include <QIcon>

class QWidget;

namespace iv {
inline constexpr const char *mint="#4ddbc1", *ice="#78b9ff", *amber="#ffbe69", *red="#ff8186", *dim="#90a7bf";
extern const char theme[];

QIcon symbol(int page,QColor color=QColor("#90dcd5"));
void tint(QWidget* w,const char* color);
} // namespace iv
