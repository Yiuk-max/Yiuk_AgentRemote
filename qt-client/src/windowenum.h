#pragma once

#include <QJsonObject>
#include <QString>

namespace yiuk::window {

// 顶层窗口枚举（window.list）与坐标查窗口（window.at）的实现。
//
// 两者都是设备本地能力：物理屏幕坐标、进程名与前台/最小化状态只能从设备端拿，
// 因此不存在脚本回退。所有 Win32 细节都收在本文件，platformevents.cpp 只做注册。

// listTopLevelWindows 枚举顶层窗口并整理成业务 JSON。
//
//   * includeHidden=false 时跳过不可见窗口；
//   * limit 由调用方钳制到 1..500（默认 200），超过即截断；
//   * 结果字段：windows（数组）、count、truncated、coordinate_space:"screen"。
QJsonObject listTopLevelWindows(bool includeHidden, bool includeAuxiliary, int limit,
                                const QString &processNameFilter = {}, const QString &titleFilter = {});

// windowAtPoint 返回物理屏幕坐标 (screenX,screenY) 处最上层顶层窗口的 JSON 描述
// （WindowFromPoint + GetAncestor(GA_ROOT)）；坐标落在没有窗口的区域时返回空对象。
// 字段与 listTopLevelWindows 的每个元素一致：handle（十进制字符串）、title、class、
// pid、process_name、rect=[left,top,right,bottom]、minimized、visible、foreground。
QJsonObject windowAtPoint(int screenX, int screenY);

}  // namespace yiuk::window
