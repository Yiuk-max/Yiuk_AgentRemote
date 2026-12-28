#pragma once

#include <QComboBox>
#include <QPointer>

class QWidget;

// 自绘圆角下拉选择框：
// 避免 Qt Fusion 原生 QComboBox 弹出层覆盖在输入框上方（选中第二项时向上弹出）、
// 以及 Windows 原生弹出容器直角底板与圆角边框叠加（“有圆又有方”）或半透明透字问题。
class YiukComboBox final : public QComboBox {
public:
    explicit YiukComboBox(QWidget *parent = nullptr);
    ~YiukComboBox() override;

    void showPopup() override;
    void hidePopup() override;
    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;

protected:
    void paintEvent(QPaintEvent *event) override;

private:
    QPointer<QWidget> popupWindow;
    qint64 lastPopupClosedMs = 0;
};
