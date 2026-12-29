#include "apphelpers.h"

#include "vision/apppaths.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QLayout>
#include <QPointer>
#include <QRandomGenerator>
#include <QTimer>

namespace {

QJsonObject readJsonObject(const QString &path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return QJsonObject{};
    const QJsonDocument document = QJsonDocument::fromJson(file.readAll());
    return document.isObject() ? document.object() : QJsonObject{};
}

// 写 JSON 统一走临时文件 + rename：读取和写入不能共用同一个 QFile
// （文件还打开时 open() 会失败），而重命名单步替换可以避免截断出半个文件。
bool writeJsonObject(const QString &path, const QJsonObject &object) {
    if (!QDir().mkpath(QFileInfo(path).absolutePath())) return false;
    const QString temporaryPath = path + QStringLiteral(".tmp");
    QFile file(temporaryPath);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    const QByteArray payload = QJsonDocument(object).toJson(QJsonDocument::Compact);
    if (file.write(payload) != payload.size()) {
        file.close();
        QFile::remove(temporaryPath);
        return false;
    }
    file.close();
    QFile::remove(path);
    if (QFile::rename(temporaryPath, path)) return true;
    QFile::remove(temporaryPath);
    return false;
}

}  // namespace


QLabel *makeLabel(const QString &text, const QString &style) {
    auto *label = new QLabel(text);
    label->setStyleSheet(style);
    return label;
}

QPushButton *makeButton(const QString &text, const QString &style) {
    auto *button = new QPushButton(text);
    button->setCursor(Qt::PointingHandCursor);
    button->setStyleSheet(style);
    return button;
}

QPushButton *makePrimaryButton(const QString &text, int height) {
    auto *button = makeButton(text);
    button->setObjectName("primary");
    const QString pad = height > 0 ? QStringLiteral("4px 16px") : QStringLiteral("12px 24px");
    const QString fontSize = height > 0 ? QStringLiteral("14px") : QStringLiteral("15px");
    button->setStyleSheet(QStringLiteral(
        "QPushButton#primary { background: #1479ed; border: 1px solid #1479ed; border-radius: 10px; "
        "color: #ffffff; font-size: %1; font-weight: 600; padding: %2; }"
        "QPushButton#primary:hover { background: #096bd7; border-color: #096bd7; }"
        "QPushButton#primary:pressed { background: #0759b5; border-color: #0759b5; }"
        "QPushButton#primary:disabled { background: #cbd5e1; border-color: #cbd5e1; color: #f8fafc; }")
        .arg(fontSize, pad));
    if (height > 0) button->setFixedHeight(height);
    return button;
}

QPushButton *makeDangerButton(const QString &text, int height) {
    auto *button = makeButton(text,
        "QPushButton { color: #a52b2b; border: 1px solid #e8bcbc; border-radius: 10px; "
        "padding: 7px 12px; background: #ffffff; } QPushButton:hover { background: #fff0f0; }");
    if (height > 0) button->setFixedHeight(height);
    return button;
}

void flashButtonGreen(QPushButton *button, int durationMs) {
    if (!button) return;
    if (!button->property("yiukFlashing").toBool()) {
        button->setProperty("yiukOrigStyle", button->styleSheet());
        button->setProperty("yiukFlashing", true);
    }
    const int gen = button->property("yiukFlashGen").toInt() + 1;
    button->setProperty("yiukFlashGen", gen);

    if (button->objectName() == QLatin1String("toolIcon")) {
        button->setStyleSheet(QStringLiteral(
            "QPushButton#toolIcon { border: 1px solid #22c55e; background: #dcfce7; border-radius: 8px; padding: 0; } "
            "QPushButton#toolIcon:hover { background: #bbf7d0; border-color: #16a34a; }"));
    } else if (button->objectName() == QLatin1String("primary")) {
        button->setStyleSheet(QStringLiteral(
            "QPushButton#primary { background: #16825d; border: 1px solid #16825d; border-radius: 10px; "
            "color: #ffffff; font-size: 14px; font-weight: 600; padding: 4px 16px; } "
            "QPushButton#primary:hover { background: #126d4e; border-color: #126d4e; }"));
    } else {
        button->setStyleSheet(QStringLiteral(
            "QPushButton { background: #16825d; border: 1px solid #16825d; border-radius: 10px; "
            "color: #ffffff; padding: 8px 12px; } "
            "QPushButton:hover { background: #126d4e; border-color: #126d4e; }"));
    }

    QPointer<QPushButton> safeButton(button);
    QTimer::singleShot(durationMs, button, [safeButton, gen] {
        if (!safeButton || safeButton->property("yiukFlashGen").toInt() != gen) return;
        safeButton->setStyleSheet(safeButton->property("yiukOrigStyle").toString());
        safeButton->setProperty("yiukFlashing", false);
    });
}

// 所有配置/会话/截图/脚本都放在程序目录下的 data\，跟随绿色目录一起走；
// 目录不可写时才回退到用户目录。
QString yiukConfigRoot() {
    return yiuk::vision::programDataPath(QString());
}

QString yiukConfigPath(const QString &name) {
    return QDir(yiukConfigRoot()).filePath(name);
}

QString defaultCommandWorkingDirectory() {
    // 命令的相对路径落点也留在程序目录里（data\work），不写到用户目录。
    return yiuk::vision::programDataPath(QStringLiteral("work"));
}

QString formatDeviceCode(const QString &digits) {
    if (digits.size() != 9) return digits;
    return digits.left(3) + " " + digits.mid(3, 3) + " " + digits.right(3);
}

QString formatTemporaryPassword(const QString &password) {
    QStringList groups;
    for (int offset = 0; offset < password.size(); offset += 8)
        groups.append(password.mid(offset, 8));
    return groups.join(" ");
}

QString generateRandomDigits(int count) {
    QString value;
    value.reserve(count);
    for (int i = 0; i < count; ++i)
        value += QString::number(QRandomGenerator::global()->bounded(10));
    return value;
}

// generateTemporaryPassword 按指定长度生成密码，字符表排除语音沟通中易混淆的字符。
QString generateTemporaryPassword(int count) {
    static const char alphabet[] = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
    const int alphabetSize = static_cast<int>(sizeof(alphabet)) - 1;
    QString value;
    value.reserve(count);
    for (int i = 0; i < count; ++i)
        value += QLatin1Char(alphabet[QRandomGenerator::global()->bounded(alphabetSize)]);
    return value;
}

QString joinJsonStringArray(const QJsonArray &array) {
    QStringList values;
    for (const QJsonValue &value : array) values.append(value.toString());
    return values.join(", ");
}

void clearLayout(QLayout *layout) {
    if (!layout) return;
    while (QLayoutItem *item = layout->takeAt(0)) {
        if (item->widget()) item->widget()->deleteLater();
        delete item;
    }
}

QJsonObject loadYiukIdentity() {
    return readJsonObject(yiukConfigPath(QStringLiteral("identity.json")));
}

bool saveYiukIdentity(const QJsonObject &patch) {
    const QString path = yiukConfigPath(QStringLiteral("identity.json"));
    QJsonObject identity = readJsonObject(path);
    for (auto it = patch.begin(); it != patch.end(); ++it) {
        identity.insert(it.key(), it.value());
    }
    return writeJsonObject(path, identity);
}
