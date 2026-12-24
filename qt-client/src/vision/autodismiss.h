#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>

namespace yiuk::vision {

// Whitelist of safe, non-destructive prompt buttons that may be dismissed
// automatically during an explicit plan wait when auto_dismiss=true.
inline bool isAutoDismissLabel(const QString &rawName) {
    const QString name = rawName.simplified().toLower();
    static const QStringList kAllowed = {
        QStringLiteral("跳过"),
        QStringLiteral("以后再说"),
        QStringLiteral("我知道了"),
        QStringLiteral("暂不升级"),
        QStringLiteral("skip"),
        QStringLiteral("not now"),
        QStringLiteral("got it"),
        QStringLiteral("remind me later"),
    };
    return kAllowed.contains(name);
}

inline bool isSensitiveDismissContext(const QJsonObject &row) {
    const QString role = row.value(QStringLiteral("role")).toString().toLower();
    if (role == QLatin1String("edit") || role == QLatin1String("textbox") ||
        role == QLatin1String("checkbox") || role == QLatin1String("radio"))
        return true;
    const QString name = row.value(QStringLiteral("name")).toString().toLower();
    static const QStringList kBlocked = {
        QStringLiteral("密码"), QStringLiteral("password"), QStringLiteral("支付"),
        QStringLiteral("pay"), QStringLiteral("删除"), QStringLiteral("delete"),
        QStringLiteral("同意并"), QStringLiteral("授权"), QStringLiteral("authorize"),
        QStringLiteral("验证码"), QStringLiteral("captcha"),
    };
    for (const auto &word : kBlocked) {
        if (name.contains(word)) return true;
    }
    return false;
}

// Returns the unique safe element index (0-based) matching the dismiss whitelist,
// or -1 if none or ambiguous (never guesses between multiple candidates).
inline int findUniqueSafeDismissIndex(const QJsonArray &rows, QString *matchedLabel = nullptr) {
    int found = -1;
    QString label;
    for (int i = 0; i < rows.size(); ++i) {
        const auto row = rows.at(i).toObject();
        if (!row.value(QStringLiteral("enabled")).toBool(false)) continue;
        if (!row.value(QStringLiteral("actions")).toArray().contains(QStringLiteral("invoke"))) continue;
        if (isSensitiveDismissContext(row)) continue;
        const QString name = row.value(QStringLiteral("name")).toString().simplified();
        if (!isAutoDismissLabel(name)) continue;
        if (found >= 0) return -1; // Ambiguous: refuse to guess.
        found = i;
        label = name;
    }
    if (found >= 0 && matchedLabel) *matchedLabel = label;
    return found;
}

}  // namespace yiuk::vision
