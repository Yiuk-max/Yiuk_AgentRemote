#pragma once

#include <QString>

namespace yiuk::vision {

// 视觉/定位操作统一的失败返回：写入错误码与错误信息，并返回 false。
inline bool failWith(QString *code, QString *message, const QString &failureCode,
                     const QString &failureMessage) {
    if (code) *code = failureCode;
    if (message) *message = failureMessage;
    return false;
}

}  // namespace yiuk::vision
