#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QLabel>
#include <QPushButton>
#include <QString>

// 窗口、页面构建器和活动窗口共用的小型控件工厂与格式化辅助函数
// 这些函数独立于 MainWindow，避免每个编译单元都依赖整个窗口类

QLabel *makeLabel(const QString &text, const QString &style = {});
QPushButton *makeButton(const QString &text, const QString &style = {});

// 页面和对话框共用的两种操作按钮样式
// height 只调整按钮尺寸；蓝色主按钮和红色危险操作样式集中定义
QPushButton *makePrimaryButton(const QString &text, int height = 0);
QPushButton *makeDangerButton(const QString &text, int height = 0);
// 复制等轻操作完成后让按钮短暂变绿再恢复原样式
void flashButtonGreen(QPushButton *button, int durationMs = 1200);

// 配置根目录为程序目录下的 data/（不可写时由 apppaths 回退到用户目录）
QString yiukConfigRoot();
QString yiukConfigPath(const QString &name);

// identity.json 是本机身份的唯一来源：设备码 + 临时密码 + password_version +
// 平台连接参数。它们必须一起提交，否则会出现“新码配旧密码”。
// saveYiukIdentity 做读-改-写合并，不会弄丢未在 patch 里出现的字段。
QJsonObject loadYiukIdentity();
bool saveYiukIdentity(const QJsonObject &patch);

QString defaultCommandWorkingDirectory();

QString formatDeviceCode(const QString &digits);
QString formatTemporaryPassword(const QString &password);
QString generateRandomDigits(int count);
// 密码使用 32 字符的 base32 字符表，并排除语音沟通中容易混淆的字符
QString generateTemporaryPassword(int count);
QString joinJsonStringArray(const QJsonArray &array);

class QLayout;
// 清空布局并异步释放其中控件。
void clearLayout(QLayout *layout);
