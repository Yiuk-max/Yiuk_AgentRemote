#include "mainwindow.h"

bool MainWindow::allowsUserQuestion(const QString &sessionId) {
    expireSessionIfNeeded(sessionId);
    const auto session = sessions.value(sessionId);
    const auto status = session.value("status").toString();
    return status == "active" || status == "approved";
}
