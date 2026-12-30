#include "mainwindow.h"

#include <QDateTime>
#include <QThread>

#ifdef Q_OS_WIN
#include <windows.h>
#endif

bool MainWindow::sessionAllowsFileRead(const QString &sessionId) {
    expireSessionIfNeeded(sessionId);
    if (!sessions.contains(sessionId)) return false;
    const QJsonObject session = sessions.value(sessionId);
    const QString status = session.value("status").toString();
    return status == "active" || status == "approved";
}


// releaseUploadState 关闭上传文件句柄、销毁校验器，按需清理临时文件
void MainWindow::releaseUploadState(const QSharedPointer<FileUploadState> &state, bool removeTemporary) {
    if (!state) return;
    if (state->file) {
        state->file->close();
        state->file->deleteLater();
        state->file = nullptr;
    }
    delete state->checksum;
    state->checksum = nullptr;
    if (removeTemporary && !state->temporaryPath.isEmpty()) QFile::remove(state->temporaryPath);
}

// 上报下载结果并释放文件和校验资源
void MainWindow::reportDownloadResultAndCleanup(const QSharedPointer<FileDownloadState> &transferState,
                                               const QString &status, bool resultKnown) {
    if (!transferState || transferState->requestId.isEmpty()) return;
    const QString fileSHA256 = status == QLatin1String("succeeded") && transferState->checksum
        ? QString::fromLatin1(transferState->checksum->result().toHex()) : QString();
    if (platform && platform->isConnected()) {
        platform->sendFileDownloadResult(transferState->sessionId, transferState->requestId, status, transferState->fileName,
                                         transferState->sentBytes, fileSHA256, resultKnown);
    }
    activeFileDownloads.remove(transferState->requestId);
    if (transferState->file) {
        transferState->file->close();
        transferState->file->deleteLater();
        transferState->file = nullptr;
    }
    delete transferState->checksum;
    transferState->checksum = nullptr;
    refreshActiveSessions();
}


// 每次最多发送一个分块，再通过事件循环调度下一块；结束或失去授权时收敛传输状态
void MainWindow::sendNextDownloadChunk(const QSharedPointer<FileDownloadState> &transferState) {
    if (!transferState) return;
    if (!activeFileDownloads.contains(transferState->requestId)) {
        if (transferState->file) {
            transferState->file->close();
            transferState->file->deleteLater();
        }
        delete transferState->checksum;
        return;
    }
    if (!sessionAllowsFileRead(transferState->sessionId)) {
        appendActivity(transferState->sessionId, QString("文件下载 %1 已停止：会话不再授权读取").arg(transferState->requestId.left(8)),
                       ActivityKind::Error);
        reportDownloadResultAndCleanup(transferState, QStringLiteral("cancelled"), true);
        return;
    }
    if (transferState->file->atEnd()) {
        reportDownloadResultAndCleanup(transferState, QStringLiteral("succeeded"), true);
        return;
    }
    constexpr qint64 chunkSize = 96 * 1024;
    const QByteArray chunk = transferState->file->read(chunkSize);
    if (chunk.isEmpty() && transferState->file->error() != QFile::NoError) {
        appendActivity(transferState->sessionId, QString("文件下载 %1 读取失败：%2").arg(transferState->requestId.left(8), transferState->file->errorString()),
                       ActivityKind::Error);
        reportDownloadResultAndCleanup(transferState, QStringLiteral("failed"), true);
        return;
    }
    constexpr qint64 maxDownloadBytes = 32LL * 1024 * 1024;
    if (transferState->sentBytes + chunk.size() > maxDownloadBytes) {
        appendActivity(transferState->sessionId, QString("文件下载 %1 已停止：文件超过 32 MiB 上限").arg(transferState->requestId.left(8)),
                       ActivityKind::Error);
        reportDownloadResultAndCleanup(transferState, QStringLiteral("failed"), true);
        return;
    }
    transferState->checksum->addData(chunk);
    transferState->sentBytes += chunk.size();
    const bool eof = transferState->file->atEnd();
    if (platform && platform->isConnected()) {
        platform->sendFileDownloadChunk(transferState->sessionId, transferState->requestId, transferState->nextSequence++, chunk, eof);
    }
    if (eof) {
        if (transferState->expectedBytes >= 0 && transferState->sentBytes != transferState->expectedBytes) {
            appendActivity(transferState->sessionId, QString("文件下载 %1 失败：读取大小与预期不一致").arg(transferState->requestId.left(8)),
                           ActivityKind::Error);
            reportDownloadResultAndCleanup(transferState, QStringLiteral("failed"), true);
            return;
        }
        appendActivity(transferState->sessionId, QString("文件下载 %1 完成：%2 字节").arg(transferState->requestId.left(8)).arg(transferState->sentBytes),
                       ActivityKind::Success);
        reportDownloadResultAndCleanup(transferState, QStringLiteral("succeeded"), true);
        return;
    }
    QTimer::singleShot(0, this, [this, transferState] { sendNextDownloadChunk(transferState); });
}


void MainWindow::onPlatformFileDownloadRequested(const QString &sessionId, const QString &requestId,
                                     const QString &remotePath) {
    auto reportTransferFailure = [this, sessionId, requestId](const QString &message) {
        appendActivity(sessionId, QString("文件下载 %1 被拒绝：%2").arg(requestId.left(8), message),
                       ActivityKind::Error);
        if (platform && platform->isConnected())
            platform->sendFileDownloadResult(sessionId, requestId, QStringLiteral("failed"), QString(), 0, QString(), true);
    };
    if (requestId.isEmpty() || activeFileDownloads.contains(requestId)) return;
    if (!sessionAllowsFileRead(sessionId)) {
        reportTransferFailure(QStringLiteral("会话未获得 read_file 权限或已结束"));
        return;
    }
    const QString sourcePath = remotePath.trimmed();
    if (sourcePath.isEmpty() || sourcePath.size() > 4096) {
        reportTransferFailure(QStringLiteral("远程路径为空或过长"));
        return;
    }
    QFileInfo sourceFileInfo(sourcePath);
    if (!sourceFileInfo.exists() || !sourceFileInfo.isFile()) {
        reportTransferFailure(QStringLiteral("远程路径不是可读取的普通文件"));
        return;
    }
    constexpr qint64 maxDownloadBytes = 32LL * 1024 * 1024;
    if (sourceFileInfo.size() > maxDownloadBytes) {
        reportTransferFailure(QStringLiteral("文件超过 32 MiB 下载上限"));
        return;
    }
    auto *file = new QFile(sourcePath, this);
    if (!file->open(QIODevice::ReadOnly)) {
        const QString error = file->errorString();
        file->deleteLater();
        reportTransferFailure(QStringLiteral("无法打开文件：%1").arg(error));
        return;
    }
    auto transferState = QSharedPointer<FileDownloadState>::create();
    transferState->sessionId = sessionId;
    transferState->requestId = requestId;
    transferState->fileName = sourceFileInfo.fileName();
    transferState->file = file;
    transferState->checksum = new QCryptographicHash(QCryptographicHash::Sha256);
    transferState->expectedBytes = sourceFileInfo.size();
    activeFileDownloads.insert(requestId, true);
    appendActivity(sessionId, QString("Agent 请求下载文件 %1（%2 字节）").arg(transferState->fileName).arg(sourceFileInfo.size()),
                   ActivityKind::Download);
    refreshActiveSessions();
    QTimer::singleShot(0, this, [this, transferState] { sendNextDownloadChunk(transferState); });
}


bool MainWindow::sessionAllowsFileWrite(const QString &sessionId) {
    const QJsonObject session = sessions.value(sessionId);
    const QString status = session.value("status").toString();
    return status == "active" || status == "approved";
}


namespace {

constexpr qint64 kMaxUploadBytes = 32LL * 1024 * 1024;

// 确保操作端提供的文件名可作为单独的路径组成部分使用
QString sanitizeUploadFileName(const QString &fileName) {
    QString baseName = fileName;
    baseName.replace(QLatin1Char('\\'), QLatin1Char('/'));
    const int lastPathSeparator = baseName.lastIndexOf(QLatin1Char('/'));
    if (lastPathSeparator >= 0) baseName = baseName.mid(lastPathSeparator + 1);
    QString sanitizedName;
    sanitizedName.reserve(baseName.size());
    for (const QChar character : baseName) {
        if (character.unicode() < 0x20 || QStringLiteral("<>:\"/|?*").contains(character)) sanitizedName += QLatin1Char('_');
        else sanitizedName += character;
    }
    sanitizedName = sanitizedName.trimmed();
    while (sanitizedName.startsWith(QLatin1Char('.'))) sanitizedName.remove(0, 1);
    if (sanitizedName.isEmpty()) sanitizedName = QStringLiteral("upload.bin");
    return sanitizedName.left(160);
}

// 上传收尾：把写满的临时文件落到目标位置
//
// overwrite 为真时用原子替换（Windows：MoveFileExW + MOVEFILE_REPLACE_EXISTING），
// 一步完成「覆盖旧文件」，避免「先 remove 再 rename」两个步骤之间目标被占用/只读导致偶发失败；
// overwrite 为假时不带 REPLACE_EXISTING：目标已存在就失败，保持「拒绝覆盖」语义
// 瞬态共享冲突做有界重试（3 次、间隔 50ms）；失败时保留原目标，临时文件由调用方删除
bool finalizeUploadFile(const QString &temporaryPath, const QString &targetPath, bool overwrite, QString *error) {
    constexpr int kMaxAttempts = 3;
    constexpr int kRetryDelayMs = 50;
    for (int attempt = 1; attempt <= kMaxAttempts; ++attempt) {
#ifdef Q_OS_WIN
        const auto *temporary = reinterpret_cast<const wchar_t *>(temporaryPath.utf16());
        const auto *target = reinterpret_cast<const wchar_t *>(targetPath.utf16());
        DWORD flags = MOVEFILE_WRITE_THROUGH;
        if (overwrite) flags |= MOVEFILE_REPLACE_EXISTING;
        if (MoveFileExW(temporary, target, flags)) return true;
        const DWORD lastError = GetLastError();
        const bool transient = lastError == ERROR_SHARING_VIOLATION || lastError == ERROR_LOCK_VIOLATION;
        if (attempt < kMaxAttempts && transient) {
            QThread::msleep(kRetryDelayMs);
            continue;
        }
        if (error) {
            if (!overwrite && lastError == ERROR_ALREADY_EXISTS)
                *error = QStringLiteral("目标文件已存在；如需覆盖请设置 overwrite=true");
            else
                *error = QStringLiteral("无法替换目标文件（Windows 错误码 %1）").arg(lastError);
        }
        return false;
#else
        Q_UNUSED(kRetryDelayMs)
        if (overwrite && QFile::exists(targetPath) && !QFile::remove(targetPath)) {
            if (error) *error = QStringLiteral("无法替换已存在的目标文件");
            return false;
        }
        if (QFile::rename(temporaryPath, targetPath)) return true;
        if (error) *error = QStringLiteral("无法写入目标文件");
        return false;
#endif
    }
    return false;
}

}  // namespace


// reportUploadResultAndCleanup 在会话仍有效时上报最终结果，并释放文件和校验资源
void MainWindow::reportUploadResultAndCleanup(const QSharedPointer<FileUploadState> &transferState, const QString &status) {
    if (!transferState || transferState->requestId.isEmpty()) return;
    const QString sessionStatusValue = sessions.value(transferState->sessionId).value("status").toString();
    const bool sessionLive = sessionStatusValue == "active" || sessionStatusValue == "approved";
    QString fileSHA256;
    if (status == QLatin1String("succeeded") && transferState->checksum)
        fileSHA256 = QString::fromLatin1(transferState->checksum->result().toHex());
    releaseUploadState(transferState, status != QLatin1String("succeeded"));
    activeFileUploads.remove(transferState->requestId);
    if (sessionLive && platform && platform->isConnected()) {
        platform->sendFileUploadResult(transferState->sessionId, transferState->requestId, status,
                                      status == QLatin1String("succeeded") ? transferState->targetPath : QString(),
                                      transferState->fileName,
                                      status == QLatin1String("succeeded") ? transferState->receivedBytes : 0,
                                      fileSHA256, true);
    }
    refreshActiveSessions();
}


// discardSessionUploads 终止会话的上传并删除临时文件，不再向平台上报结果
// 会话已由平台结束或因断线失效
void MainWindow::discardSessionUploads(const QString &sessionId) {
    const QStringList requestIds = activeFileUploads.keys();
    for (const QString &requestId : requestIds) {
        QSharedPointer<FileUploadState> transferState = activeFileUploads.value(requestId);
        if (!transferState || transferState->sessionId != sessionId) continue;
        appendActivity(sessionId, QString("文件上传 %1 已停止：会话已结束").arg(requestId.left(8)),
                       ActivityKind::Error);
        releaseUploadState(transferState, true);
        activeFileUploads.remove(requestId);
    }
    refreshActiveSessions();
}


void MainWindow::onPlatformFileUploadRequested(const QString &sessionId, const QString &requestId,
                                               const QString &remotePath, const QString &fileName,
                                               qint64 fileSize, const QString &sha256, bool overwrite) {
    auto reportTransferFailure = [this, sessionId, requestId, fileName](const QString &message) {
        appendActivity(sessionId, QString("文件上传 %1 被拒绝：%2").arg(requestId.left(8), message),
                       ActivityKind::Error);
        if (platform && platform->isConnected())
            platform->sendFileUploadResult(sessionId, requestId, QStringLiteral("failed"), QString(),
                                           fileName, 0, QString(), true);
    };
    if (requestId.isEmpty() || activeFileUploads.contains(requestId)) return;
    if (!sessionAllowsFileWrite(sessionId)) {
        reportTransferFailure(QStringLiteral("会话未获得 write_file 权限或已结束"));
        return;
    }
    if (fileSize < 0 || fileSize > kMaxUploadBytes) {
        reportTransferFailure(QStringLiteral("文件超过 32 MiB 上传上限"));
        return;
    }
    if (sha256.size() > 128) {
        reportTransferFailure(QStringLiteral("校验值过长"));
        return;
    }

    const QString sanitizedFileName = sanitizeUploadFileName(fileName);
    const QString requestedPath = remotePath.trimmed();
    QString targetPath;
    if (requestedPath.isEmpty()) {
        const QString dir = QDir(yiukConfigRoot()).filePath("uploads");
        targetPath = QDir(dir).filePath(QString("%1-%2").arg(QDateTime::currentMSecsSinceEpoch()).arg(sanitizedFileName));
    } else {
        if (!QDir::isAbsolutePath(requestedPath)) {
            reportTransferFailure(QStringLiteral("远程路径必须是绝对路径"));
            return;
        }
        const QFileInfo requestedInfo(requestedPath);
        targetPath = requestedInfo.isDir() ? QDir(requestedPath).filePath(sanitizedFileName) : requestedPath;
    }
    if (targetPath.isEmpty() || targetPath.size() > 4096) {
        reportTransferFailure(QStringLiteral("目标路径无效或过长"));
        return;
    }
    const QFileInfo targetInfo(targetPath);
    if (targetInfo.exists() && !overwrite) {
        reportTransferFailure(QStringLiteral("目标文件已存在；如需覆盖请设置 overwrite=true"));
        return;
    }
    if (!QDir().mkpath(targetInfo.absolutePath())) {
        reportTransferFailure(QStringLiteral("无法创建目标目录"));
        return;
    }
    const QString tempPath = targetPath + QString(".yiuk-upload-%1.part").arg(requestId.left(8));
    QFile::remove(tempPath);
    auto *file = new QFile(tempPath, this);
    if (!file->open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        const QString error = file->errorString();
        file->deleteLater();
        reportTransferFailure(QStringLiteral("无法创建目标文件：%1").arg(error));
        return;
    }
    auto transferState = QSharedPointer<FileUploadState>::create();
    transferState->sessionId = sessionId;
    transferState->requestId = requestId;
    transferState->targetPath = targetPath;
    transferState->temporaryPath = tempPath;
    transferState->fileName = sanitizedFileName;
    transferState->file = file;
    transferState->checksum = new QCryptographicHash(QCryptographicHash::Sha256);
    transferState->expectedBytes = fileSize;
    transferState->expectedSha256 = sha256.toLower();
    transferState->overwrite = overwrite;
    activeFileUploads.insert(requestId, transferState);
    appendActivity(sessionId, QString("Agent 开始上传文件 %1（%2 字节）→ %3").arg(sanitizedFileName).arg(fileSize).arg(targetPath),
                   ActivityKind::Upload);
    refreshActiveSessions();
    if (fileSize == 0) {
        // 空文件不包含数据分块；文件信息由请求元数据携带
        // 先把临时文件句柄关掉，再原子落到目标（覆盖与否遵循 overwrite，与分块路径一致）
        transferState->file->close();
        transferState->file->deleteLater();
        transferState->file = nullptr;
        QString replaceError;
        if (!finalizeUploadFile(tempPath, targetPath, overwrite, &replaceError)) {
            appendActivity(sessionId, QString("文件上传 %1 失败：%2").arg(requestId.left(8), replaceError),
                           ActivityKind::Error);
            reportUploadResultAndCleanup(transferState, QStringLiteral("failed"));
            return;
        }
        appendActivity(sessionId, QString("文件上传 %1 完成：0 字节").arg(requestId.left(8)),
                       ActivityKind::Success);
        reportUploadResultAndCleanup(transferState, QStringLiteral("succeeded"));
    }
}


void MainWindow::onPlatformFileUploadChunk(const QString &sessionId, const QString &requestId,
                                           quint64 sequence, const QString &base64Data, bool eof) {
    auto transferState = activeFileUploads.value(requestId);
    if (!transferState || transferState->sessionId != sessionId || !transferState->file) return;
    auto reportTransferFailure = [this, transferState, requestId](const QString &message) {
        appendActivity(transferState->sessionId, QString("文件上传 %1 失败：%2").arg(requestId.left(8), message),
                       ActivityKind::Error);
        reportUploadResultAndCleanup(transferState, QStringLiteral("failed"));
    };
    if (!sessionAllowsFileWrite(sessionId)) {
        appendActivity(sessionId, QString("文件上传 %1 已停止：会话不再授权写入").arg(requestId.left(8)),
                       ActivityKind::Error);
        reportUploadResultAndCleanup(transferState, QStringLiteral("cancelled"));
        return;
    }
    if (sequence != transferState->expectedSequence) {
        reportTransferFailure(QStringLiteral("分块序号不连续"));
        return;
    }
    const QByteArray chunk = QByteArray::fromBase64(base64Data.toLatin1());
    if (chunk.isEmpty() && !base64Data.isEmpty()) {
        reportTransferFailure(QStringLiteral("分块数据不是有效的 Base64"));
        return;
    }
    if (transferState->receivedBytes + chunk.size() > kMaxUploadBytes ||
        (transferState->expectedBytes > 0 && transferState->receivedBytes + chunk.size() > transferState->expectedBytes)) {
        reportTransferFailure(QStringLiteral("写入字节数超过声明的文件大小"));
        return;
    }
    if (!chunk.isEmpty() && transferState->file->write(chunk) != chunk.size()) {
        reportTransferFailure(QStringLiteral("写入目标文件失败：%1").arg(transferState->file->errorString()));
        return;
    }
    transferState->checksum->addData(chunk);
    transferState->receivedBytes += chunk.size();
    transferState->expectedSequence++;
    if (!eof) return;

    transferState->file->flush();
    transferState->file->close();
    transferState->file->deleteLater();
    transferState->file = nullptr;
    if (transferState->receivedBytes != transferState->expectedBytes) {
        appendActivity(sessionId, QString("文件上传 %1 失败：收到 %2 字节，声明 %3 字节")
                                   .arg(requestId.left(8)).arg(transferState->receivedBytes).arg(transferState->expectedBytes),
                       ActivityKind::Error);
        reportUploadResultAndCleanup(transferState, QStringLiteral("failed"));
        return;
    }
    if (!transferState->expectedSha256.isEmpty()) {
        const QString actualSHA256 = QString::fromLatin1(transferState->checksum->result().toHex());
        if (actualSHA256 != transferState->expectedSha256) {
            appendActivity(sessionId, QString("文件上传 %1 失败：校验值不一致").arg(requestId.left(8)),
                           ActivityKind::Error);
            reportUploadResultAndCleanup(transferState, QStringLiteral("failed"));
            return;
        }
    }
    QString replaceError;
    if (!finalizeUploadFile(transferState->temporaryPath, transferState->targetPath,
                            transferState->overwrite, &replaceError)) {
        appendActivity(sessionId, QString("文件上传 %1 失败：%2")
                                   .arg(requestId.left(8), replaceError),
                       ActivityKind::Error);
        reportUploadResultAndCleanup(transferState, QStringLiteral("failed"));
        return;
    }
    appendActivity(sessionId, QString("文件上传 %1 完成：%2 字节 → %3")
                               .arg(requestId.left(8)).arg(transferState->receivedBytes).arg(transferState->targetPath),
                   ActivityKind::Success);
    reportUploadResultAndCleanup(transferState, QStringLiteral("succeeded"));
}


