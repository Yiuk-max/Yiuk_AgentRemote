#include "mainwindow.h"
#include "apphelpers.h"

#include <QApplication>
#include <QDir>
#include <QIcon>
#include <QLocalServer>
#include <QLocalSocket>
#include <QLockFile>
#include <QPalette>
#include <QThread>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif


int main(int argc, char *argv[]) {
    QApplication app(argc, argv);
    app.setApplicationName("Yiuk Device Assist");
    app.setOrganizationName("Yiuk");
    // Inherited by the main window and dialogs, including the Windows taskbar.
    app.setWindowIcon(QIcon(QStringLiteral(":/icons/app.ico")));

    // The local bridge and the platform registration both identify this machine by
    // device code, so allowing two GUI processes would create duplicate owners.
    const QString configRoot = yiukConfigRoot();
    QDir().mkpath(configRoot);
    QLockFile instanceLock(QDir(configRoot).filePath("client-instance.lock"));
    instanceLock.setStaleLockTime(5000);
    const QString instanceServerName = QStringLiteral("Yiuk.DeviceAssist.SingleInstance");
    if (!instanceLock.tryLock(100)) {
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
    app.setPalette(palette);
    // 工具提示是没有父控件的顶层弹窗，无法继承 MainWindow 的白色底板样式
    // 其他样式仍由 MainWindow 提供
    app.setStyleSheet("QToolTip { background: #ffffff; color: #263446; border: 1px solid #e1e7ef; "
                      "border-radius: 6px; padding: 5px 8px; font-size: 12px; }");
    MainWindow window;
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
    window.show();
    return app.exec();
}
