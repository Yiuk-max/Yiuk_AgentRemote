#include "windowimage.h"
#include "screengrab.h"

#include <algorithm>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPainter>
#include <QRegion>
#include <windows.h>

namespace yiuk::vision {

QRect windowFrame(quintptr handle) {
    RECT rect{};
    if (!GetWindowRect(reinterpret_cast<HWND>(handle), &rect)) return {};
    const qint64 w = qint64(rect.right) - rect.left, h = qint64(rect.bottom) - rect.top;
    if (w <= 0 || h <= 0 || w > 16384 || h > 16384 || w * h > 24 * 1024 * 1024) return {};
    return {int(rect.left), int(rect.top), int(w), int(h)};
}

QImage renderWindow(quintptr handle, const QRect &frame, int maxWidth) {
    const HWND hwnd = reinterpret_cast<HWND>(handle);
    DWORD affinity = 0;
    DWORD_PTR pingResult = 0;
    // PrintWindow 会向目标窗口同步发送 WM_PRINT；先用 SendMessageTimeoutW 探测消息循环，
    // 防止目标窗口短暂卡顿（尚未触发 IsHungAppWindow 的 5s 阈值）时把客户端线程永久卡死。
    if (maxWidth < 1 || frame.isEmpty() || frame != windowFrame(handle) || IsHungAppWindow(hwnd) ||
        !SendMessageTimeoutW(hwnd, WM_NULL, 0, 0, SMTO_ABORTIFHUNG | SMTO_BLOCK, 400, &pingResult) ||
        (GetWindowDisplayAffinity(hwnd, &affinity) && affinity != WDA_NONE)) return {};
    // PrintWindow asks this HWND to paint. Never use a desktop BitBlt fallback: the region
    // might contain a completely different application if the target is covered.
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = frame.width();
    info.bmiHeader.biHeight = -frame.height();
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    HDC dc = CreateCompatibleDC(nullptr);
    if (!dc) return {};
    void *bits = nullptr;
    HBITMAP bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    HGDIOBJ previous = bitmap ? SelectObject(dc, bitmap) : nullptr;
    QImage out;
    if (bits && previous && previous != HGDI_ERROR) {
        QImage view(static_cast<uchar *>(bits), frame.width(), frame.height(), QImage::Format_RGB32);
        view.fill(Qt::black);
        if (PrintWindow(hwnd, dc, PW_RENDERFULLCONTENT)) {
            GdiFlush();
            // Some GPU/compositor windows return success but never draw. Don't send an
            // all-black image with convincing-looking numbered controls overlaid on it.
            const auto *pixels = static_cast<const QRgb *>(bits);
            const auto end = pixels + frame.width() * frame.height();
            if (std::any_of(pixels, end, [](QRgb pixel) { return pixel & 0x00ffffff; })) {
                out = view.width() > maxWidth ? scaleToWidth(view, maxWidth) : view.copy();
            }
        }
        SelectObject(dc, previous);
    }
    if (bitmap) DeleteObject(bitmap);
    DeleteDC(dc);
    return out;
}

int markWindowControls(QImage &image, const QRect &frame, const QJsonArray &elements,
                       QJsonArray *drawnMarks) {
    if (frame.isEmpty() || image.isNull()) return 0;
    QPainter painter(&image);
    QFont font = painter.font();
    font.setPixelSize(13);
    font.setBold(true);
    painter.setFont(font);
    const QFontMetrics metrics(font);
    QRegion used;
    int count = 0;
    int marksBytes = 2; // "[]"
    constexpr int maxMarksBytes = 20 * 1024;
    const double sx = double(image.width()) / frame.width(), sy = double(image.height()) / frame.height();
    for (const auto &value : elements) {
        const auto row = value.toObject();
        const auto rect = row.value("rect").toArray(), actions = row.value("actions").toArray();
        if (rect.size() != 4 || actions.isEmpty() || !row.value("enabled").toBool()) continue;
        // Clip in screen space before scaling. Keep the original element number even if
        // earlier controls are outside the viewport or have no supported action.
        const int left = qMax(frame.left(), rect[0].toInt()), top = qMax(frame.top(), rect[1].toInt());
        const int right = qMin(frame.right() + 1, rect[2].toInt()), bottom = qMin(frame.bottom() + 1, rect[3].toInt());
        if (left >= right || top >= bottom) continue;
        const QRect box(qRound((left - frame.left()) * sx), qRound((top - frame.top()) * sy),
                        qRound((right - left) * sx), qRound((bottom - top) * sy));
        if (box.width() < 5 || box.height() < 5) continue;
        const auto tag = row.value("element").toString();
        const int w = metrics.horizontalAdvance(tag) + 8, h = metrics.height() + 2;
        if (w > image.width() || h > image.height()) continue;
        const QColor color = actions.contains("set_value") ? QColor(0, 112, 90) : QColor(17, 74, 190);
        const int x = qBound(0, box.x(), image.width() - w);
        const int y = qBound(0, box.y(), image.height() - h);
        for (const QPoint &p : {QPoint(x, y - h), QPoint(x, y), QPoint(box.right() - w + 1, y),
                                QPoint(x, box.bottom() + 1)}) {
            const QRect badge(p, QSize(w, h));
            if (!image.rect().contains(badge) || used.intersects(badge)) continue;
            painter.setPen(QPen(color, 2));
            painter.drawRect(box.adjusted(0, 0, -1, -1));
            painter.fillRect(badge, color);
            painter.setPen(Qt::white);
            painter.drawText(badge, Qt::AlignCenter, tag);
            used += badge;
            ++count;
            if (drawnMarks && marksBytes < maxMarksBytes) {
                bool ok = false;
                const int markNum = tag.startsWith(QLatin1Char('#')) ? tag.mid(1).toInt(&ok) : 0;
                if (ok && markNum > 0) {
                    QString name = row.value("name").toString().simplified();
                    if (name.size() > 60) name = name.left(60);
                    QJsonObject entry{
                        {"mark", markNum},
                        {"element", tag},
                        {"role", row.value("role").toString()},
                        {"name", name},
                        {"center", QJsonArray{box.center().x(), box.center().y()}},
                        {"actions", actions},
                    };
                    const QString automationId = row.value("automation_id").toString();
                    if (!automationId.isEmpty() && automationId.size() <= 64)
                        entry.insert("automation_id", automationId);
                    const int entryBytes = QJsonDocument(entry).toJson(QJsonDocument::Compact).size() + 1;
                    if (marksBytes + entryBytes <= maxMarksBytes) {
                        drawnMarks->append(entry);
                        marksBytes += entryBytes;
                    }
                }
            }
            break;
        }
    }
    return count;
}

}  // namespace yiuk::vision
