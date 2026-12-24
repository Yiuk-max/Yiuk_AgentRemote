#pragma once

#include <QImage>
#include <QJsonArray>
#include <QRect>

namespace yiuk::vision {

// Window-local pixels are never a desktop coordinate base. The rect is the outer Win32
// window, including the non-client area, not the DWM extended frame or the client area.
QRect windowFrame(quintptr handle);
QImage renderWindow(quintptr handle, const QRect &frame, int maxWidth);
int markWindowControls(QImage &image, const QRect &frame, const QJsonArray &elements,
                       QJsonArray *drawnMarks = nullptr);

}  // namespace yiuk::vision
