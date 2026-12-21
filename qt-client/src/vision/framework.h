#pragma once

#include <QString>

namespace yiuk::vision {

enum class WindowFramework {
    Unknown,
    Qt,
    Electron,
    Cef,
    Chromium,
};

WindowFramework detectWindowFramework(quintptr handle, quint32 pid);
QString frameworkName(WindowFramework framework);
QString uiaCoordinateSpace(WindowFramework framework);
QString compatibilityFor(WindowFramework framework);
double uiaScaleForWindow(quintptr handle, WindowFramework framework);
double uiaScaleForDpi(WindowFramework framework, uint dpi);

}  // namespace yiuk::vision
