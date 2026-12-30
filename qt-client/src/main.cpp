#include "mainwindow.h"
#include "apphelpers.h"
#include "i18n.h"
#include "watchdog.h"

#include <QApplication>
#include <QDir>
#include <QEvent>
#include <QFontMetrics>
#include <QGuiApplication>
#include <QHelpEvent>
#include <QIcon>
#include <QLocalServer>
#include <QLocalSocket>
#include <QLockFile>
#include <QPainter>
#include <QPalette>
#include <QPointer>
#include <QScreen>
#include <QThread>
#include <QTimer>
#include <QWidget>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace {

// 扁长极简风自绘工具提示：避免 Windows 原生 QTipLabel 继承透明背景发黑或圆角外侧露黑边，
// 保持与主界面一致的浅色圆角卡片风格。
class MinimalToolTipBubble final : public QWidget {
public:
    MinimalToolTipBubble()
        : QWidget(nullptr, Qt::ToolTip | Qt::FramelessWindowHint |
                               Qt::WindowTransparentForInput | Qt::WindowDoesNotAcceptFocus) {
        setAttribute(Qt::WA_TranslucentBackground, true);
        setAttribute(Qt::WA_ShowWithoutActivating, true);
        setAttribute(Qt::WA_TransparentForMouseEvents, true);
        QFont f = font();
        f.setPixelSize(11);
        setFont(f);
    }

    void showTip(QWidget *target, const QString &text, const QPoint &globalPos) {
        const QString singleLine = text.simplified();
        if (!target || singleLine.isEmpty()) {
            hide();
            return;
        }
        anchor = target;
        tipText = singleLine;
        const QFontMetrics fm(font());
        constexpr int kPadX = 9;
        constexpr int kPadY = 3;
        constexpr int kShadowPad = 6;
        const int textW = fm.horizontalAdvance(tipText) + 2;
        const int cardW = qMax(textW + kPadX * 2, 32);
        const int cardH = qMax(fm.height() + kPadY * 2, 21);
        cardSize = QSize(cardW, cardH);
        resize(cardW + kShadowPad * 2, cardH + kShadowPad * 2);

        QPoint pos;
        const QRect widgetGlobal(target->mapToGlobal(QPoint(0, 0)), target->size());
        if (target->width() <= 64 && target->height() <= 44) {
            // 小型图标/窗口按钮：居中贴近按钮正下方，视觉更干净对齐
            pos = QPoint(widgetGlobal.center().x() - cardW / 2 - kShadowPad,
                         widgetGlobal.bottom() + 6 - kShadowPad);
        } else {
            pos = QPoint(globalPos.x() - kShadowPad, globalPos.y() + 18 - kShadowPad);
        }

        if (QScreen *screen = QGuiApplication::screenAt(globalPos)) {
            const QRect avail = screen->availableGeometry();
            const int minX = avail.left() + 4 - kShadowPad;
            const int maxX = avail.right() - 4 - cardW - kShadowPad;
            pos.setX(qBound(minX, pos.x(), maxX));
            if (pos.y() + kShadowPad + cardH > avail.bottom() - 4) {
                pos.setY(widgetGlobal.top() - cardH - 6 - kShadowPad);
            }
            const int minY = avail.top() + 4 - kShadowPad;
            const int maxY = avail.bottom() - 4 - cardH - kShadowPad;
            pos.setY(qBound(minY, pos.y(), maxY));
        }

        move(pos);
        show();
        raise();
        update();
    }

    QWidget *currentAnchor() const { return anchor.data(); }

protected:
    void paintEvent(QPaintEvent *) override {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);
        constexpr int kShadowPad = 6;
        const QRectF card(kShadowPad + 0.5, kShadowPad + 0.5,
                          cardSize.width() - 1.0, cardSize.height() - 1.0);
        const qreal radius = 6.0;

        // 极轻柔和阴影，贴近主界面卡片风格
        for (int i = 3; i >= 1; --i) {
            const qreal spread = i * 1.1;
            const int alpha = (4 - i) * 7;
            painter.setPen(Qt::NoPen);
            painter.setBrush(QColor(24, 34, 48, alpha));
            painter.drawRoundedRect(card.adjusted(-spread, -spread * 0.4 + i * 0.6,
                                                  spread, spread * 0.8 + i * 0.6),
                                    radius + spread * 0.5, radius + spread * 0.5);
        }

        painter.setBrush(QColor(255, 255, 255, 252));
        painter.setPen(QPen(QColor("#dce3ec"), 1.0));
        painter.drawRoundedRect(card, radius, radius);

        painter.setPen(QColor("#263446"));
        painter.setFont(font());
        painter.drawText(card, Qt::AlignCenter | Qt::TextSingleLine, tipText);
    }

private:
    QPointer<QWidget> anchor;
    QString tipText;
    QSize cardSize;
};

class MinimalToolTipFilter final : public QObject {
public:
    explicit MinimalToolTipFilter(QObject *parent = nullptr) : QObject(parent) {
        hideTimer.setSingleShot(true);
        hideTimer.setInterval(10000);
        connect(&hideTimer, &QTimer::timeout, this, [this] { dismiss(); });
    }

    ~MinimalToolTipFilter() override { delete bubble; }

protected:
    bool eventFilter(QObject *watched, QEvent *event) override {
        switch (event->type()) {
        case QEvent::ToolTip: {
            auto *widget = qobject_cast<QWidget *>(watched);
            auto *help = static_cast<QHelpEvent *>(event);
            if (!widget) return false;
            const QString tip = widget->toolTip().trimmed();
            if (tip.isEmpty()) {
                dismiss();
                return false;
            }
            if (!bubble) bubble = new MinimalToolTipBubble();
            bubble->showTip(widget, tip, help->globalPos());
            hideTimer.start();
            event->accept();
            return true;
        }
        case QEvent::Leave:
        case QEvent::Hide:
        case QEvent::Close:
            if (bubble && bubble->isVisible() && watched == bubble->currentAnchor()) {
                dismiss();
            }
            break;
        case QEvent::MouseButtonPress:
        case QEvent::MouseButtonDblClick:
        case QEvent::Wheel:
        case QEvent::KeyPress:
        case QEvent::ApplicationDeactivate:
        case QEvent::WindowDeactivate:
            if (bubble && bubble->isVisible()) {
                dismiss();
            }
            break;
        default:
            break;
        }
        return false;
    }

private:
    void dismiss() {
        hideTimer.stop();
        if (bubble) bubble->hide();
    }

    MinimalToolTipBubble *bubble = nullptr;
    QTimer hideTimer;
};

}  // namespace


int main(int argc, char *argv[]) {
    QApplication app(argc, argv);
    app.setApplicationName("Yiuk Device Assist");
    app.setOrganizationName("Yiuk");
    yiuk::i18n::loadLanguage();
    // Inherited by the main window and dialogs, including the Windows taskbar.
    app.setWindowIcon(QIcon(QStringLiteral(":/icons/app.ico")));

    // 解析看门狗自动重启传递的参数：等待旧实例退出，以及后台静默恢复。
    qint64 waitPid = 0;
    bool autoRestarted = false;
    const QStringList args = app.arguments();
    for (int i = 1; i < args.size(); ++i) {
        if (args.at(i) == QLatin1String("--wait-pid") && i + 1 < args.size()) {
            waitPid = args.at(++i).toLongLong();
        } else if (args.at(i) == QLatin1String("--auto-restarted")) {
            autoRestarted = true;
        }
    }
    if (waitPid > 0) {
        ClientWatchdog::waitForPreviousProcess(waitPid, 5000);
    }

    // 单实例锁避免两个 GUI 进程同时以同一设备身份注册。
    const QString configRoot = yiukConfigRoot();
    QDir().mkpath(configRoot);
    QLockFile instanceLock(QDir(configRoot).filePath("client-instance.lock"));
    instanceLock.setStaleLockTime(5000);
    const QString instanceServerName = QStringLiteral("Yiuk.DeviceAssist.SingleInstance");
    bool locked = instanceLock.tryLock(100);
    if (!locked && waitPid > 0) {
        // 重启交接阶段短时间重试拿锁，避免旧进程刚释放锁但文件系统尚未同步。
        for (int attempt = 0; attempt < 25 && !locked; ++attempt) {
            QThread::msleep(100);
            locked = instanceLock.tryLock(100);
        }
    }
    if (!locked) {
#ifdef Q_OS_WIN
        // 第二个实例是用户刚启动的（通常持有前台权限）：把前台权限让给已运行的实例，
        // 否则 Windows 的前台锁会拒绝第一个实例的 SetForegroundWindow。
        qint64 ownerPid = 0;
        if (instanceLock.getLockInfo(&ownerPid, nullptr, nullptr) && ownerPid > 0)
            AllowSetForegroundWindow(static_cast<DWORD>(ownerPid));
        else
            AllowSetForegroundWindow(ASFW_ANY);
#endif
        QLocalSocket socket;
        // 第一个实例可能刚拿到锁、还没开始 listen；短时间重试，
        // 避免双击过快时第二个实例连接失败就静默退出。
        bool connected = false;
        for (int attempt = 0; attempt < 40 && !connected; ++attempt) {
            socket.connectToServer(instanceServerName, QIODevice::WriteOnly);
            connected = socket.waitForConnected(100);
            if (!connected) QThread::msleep(50);
        }
        if (connected) {
            socket.write("show\n");
            socket.flush();
            socket.waitForBytesWritten(500);
            socket.disconnectFromServer();
        }
        return 0;
    }
    QLocalServer::removeServer(instanceServerName);
    QLocalServer instanceServer;
    instanceServer.listen(instanceServerName);

    app.setStyle("Fusion");
    QPalette palette;
    palette.setColor(QPalette::Window, QColor("#ffffff"));
    palette.setColor(QPalette::WindowText, QColor("#182230"));
    palette.setColor(QPalette::Base, QColor("#ffffff"));
    palette.setColor(QPalette::AlternateBase, QColor("#f5f7fa"));
    palette.setColor(QPalette::Text, QColor("#182230"));
    palette.setColor(QPalette::Button, QColor("#ffffff"));
    palette.setColor(QPalette::ButtonText, QColor("#263446"));
    palette.setColor(QPalette::Highlight, QColor("#1479ed"));
    palette.setColor(QPalette::HighlightedText, QColor("#ffffff"));
    palette.setColor(QPalette::ToolTipBase, QColor("#ffffff"));
    palette.setColor(QPalette::ToolTipText, QColor("#263446"));
    app.setPalette(palette);
    // 兜底工具提示样式（常规控件走下方自绘极简工具提示气泡）
    app.setStyleSheet("QToolTip { background-color: #ffffff; color: #263446; border: 1px solid #dce3ec; "
                      "padding: 2px 8px; font-size: 11px; }");
    MinimalToolTipFilter toolTipFilter(&app);
    app.installEventFilter(&toolTipFilter);
    MainWindow window;
    window.setBeforeRestartCallback([&] {
        instanceServer.close();
        instanceLock.unlock();
    });
    QObject::connect(&instanceServer, &QLocalServer::newConnection, &window, [&] {
        while (instanceServer.hasPendingConnections()) {
            QLocalSocket *socket = instanceServer.nextPendingConnection();
            // 只要收到第二个实例的连接就唤起窗口：不依赖 readyRead——
            // 对方可能在我们挂上 readyRead 之前就已经把 "show\n" 写进缓冲区。
            window.showMainWindow();
            if (socket->bytesAvailable() > 0) socket->readAll();
            QObject::connect(socket, &QLocalSocket::readyRead, socket, [socket] { socket->readAll(); });
            QObject::connect(socket, &QLocalSocket::disconnected, socket, &QObject::deleteLater);
        }
    });
    if (autoRestarted) {
        window.notifyAutoRestarted();
    } else {
        window.show();
    }
    return app.exec();
}
