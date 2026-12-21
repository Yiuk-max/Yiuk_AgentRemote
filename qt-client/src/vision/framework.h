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

// Application-specific interaction defaults are stored in the device owner's settings.
// The executable name is used as a stable key; the returned mode is one of auto,
// structured, visual or pixel.
QString foregroundProcessName();
QString applicationInteractionMode(const QString &processName);

}  // namespace yiuk::vision
