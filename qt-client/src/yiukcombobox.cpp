#include "yiukcombobox.h"

#include <QDateTime>
#include <QEvent>
#include <QFontMetrics>
#include <QGuiApplication>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QScreen>
#include <QVBoxLayout>

#include <functional>

namespace {

class ComboOptionRow final : public QWidget {
public:
    ComboOptionRow(const QString &label, bool isSelected, std::function<void()> onSelect, QWidget *parent)
        : QWidget(parent), text(label), selected(isSelected), callback(std::move(onSelect)) {
        setFixedHeight(34);
        setCursor(Qt::PointingHandCursor);
        setAttribute(Qt::WA_Hover, true);
        setMouseTracking(true);
    }

protected:
    void enterEvent(QEnterEvent *event) override {
        hovered = true;
        update();
        QWidget::enterEvent(event);
    }

    void leaveEvent(QEvent *event) override {
        hovered = false;
        update();
        QWidget::leaveEvent(event);
    }

    void mousePressEvent(QMouseEvent *event) override {
        if (event->button() == Qt::LeftButton) {
            pressed = true;
            update();
            event->accept();
            return;
        }
        QWidget::mousePressEvent(event);
    }

    void mouseReleaseEvent(QMouseEvent *event) override {
        if (event->button() == Qt::LeftButton) {
            const bool inside = rect().contains(event->pos());
            pressed = false;
            update();
            if (inside && callback) {
                callback();
            }
            event->accept();
            return;
        }
        QWidget::mouseReleaseEvent(event);
    }

    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);

        if (selected || hovered || pressed) {
            const QColor bg = selected
                ? QColor(0xe8, 0xf1, 0xfd)
                : (pressed ? QColor(0xe2, 0xe8, 0xf0) : QColor(0xf1, 0xf5, 0xf9));
            p.setPen(Qt::NoPen);
            p.setBrush(bg);
            p.drawRoundedRect(QRectF(rect()), 6.0, 6.0);
        }

        QFont f = font();
        f.setPixelSize(14);
        f.setWeight(selected ? QFont::DemiBold : QFont::Normal);
        p.setFont(f);
        p.setPen(selected ? QColor(0x12, 0x6f, 0xe0) : QColor(0x26, 0x34, 0x46));

        const QRect textRect(8, 0, qMax(0, width() - 32), height());
        const QString elided = p.fontMetrics().elidedText(text, Qt::ElideRight, textRect.width());
        p.drawText(textRect, Qt::AlignLeft | Qt::AlignVCenter, elided);

        if (selected) {
            const qreal cx = width() - 15.0;
            const qreal cy = height() / 2.0;
            QPainterPath check;
            check.moveTo(cx - 4.5, cy + 0.2);
            check.lineTo(cx - 1.3, cy + 3.4);
            check.lineTo(cx + 4.8, cy - 3.2);
            p.setPen(QPen(QColor(0x12, 0x6f, 0xe0), 1.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p.setBrush(Qt::NoBrush);
            p.drawPath(check);
        }
    }

private:
    QString text;
    bool selected = false;
    bool hovered = false;
    bool pressed = false;
    std::function<void()> callback;
};

class ComboDropdownPopup final : public QWidget {
public:
    explicit ComboDropdownPopup(std::function<void()> onClosed, QWidget *parent = nullptr)
        : QWidget(parent, Qt::Popup | Qt::FramelessWindowHint | Qt::NoDropShadowWindowHint),
          closedCallback(std::move(onClosed)) {
        setAttribute(Qt::WA_TranslucentBackground, true);
        setAttribute(Qt::WA_DeleteOnClose, true);
        setAutoFillBackground(false);
    }

protected:
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        // 100% 不透明纯白圆角底板 + 细边框：彻底杜绝直角外框与底层文字透出
        const QRectF cardRect = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
        p.setPen(QPen(QColor(0xcb, 0xd5, 0xe1), 1.0));
        p.setBrush(QColor(0xff, 0xff, 0xff));
        p.drawRoundedRect(cardRect, 8.0, 8.0);
    }

    void hideEvent(QHideEvent *event) override {
        QWidget::hideEvent(event);
        if (!notifiedClose) {
            notifiedClose = true;
            if (closedCallback) closedCallback();
        }
    }

private:
    bool notifiedClose = false;
    std::function<void()> closedCallback;
};

}  // namespace

YiukComboBox::YiukComboBox(QWidget *parent) : QComboBox(parent) {
    setFixedHeight(36);
    setCursor(Qt::PointingHandCursor);
    setAttribute(Qt::WA_Hover, true);
    setFocusPolicy(Qt::StrongFocus);
}

YiukComboBox::~YiukComboBox() {
    if (popupWindow) {
        popupWindow->close();
    }
}

QSize YiukComboBox::sizeHint() const {
    QFont f = font();
    f.setPixelSize(14);
    const QFontMetrics fm(f);
    int maxTextWidth = 64;
    for (int i = 0; i < count(); ++i) {
        maxTextWidth = qMax(maxTextWidth, fm.horizontalAdvance(itemText(i)));
    }
    return QSize(maxTextWidth + 48, 36);
}

QSize YiukComboBox::minimumSizeHint() const {
    return QSize(110, 36);
}

void YiukComboBox::showPopup() {
    if (count() <= 0 || !isEnabled()) return;
    if (popupWindow) {
        hidePopup();
        return;
    }
    // 点击已展开的下拉框本身时，Qt::Popup 会先因外部点击自动关闭，
    // 这里屏蔽紧随其后的同一次点击重开，实现干净的点击收起。
    if (QDateTime::currentMSecsSinceEpoch() - lastPopupClosedMs < 120) {
        return;
    }

    QPointer<YiukComboBox> self(this);
    auto *popup = new ComboDropdownPopup([self] {
        if (!self) return;
        self->lastPopupClosedMs = QDateTime::currentMSecsSinceEpoch();
        self->popupWindow = nullptr;
        self->update();
    }, window());

    auto *layout = new QVBoxLayout(popup);
    layout->setContentsMargins(4, 4, 4, 4);
    layout->setSpacing(2);

    const int activeIndex = currentIndex();
    for (int i = 0; i < count(); ++i) {
        auto *row = new ComboOptionRow(itemText(i), i == activeIndex, [self, popup, i] {
            if (popup) popup->close();
            if (!self) return;
            if (self->currentIndex() != i) {
                self->setCurrentIndex(i);
            }
        }, popup);
        layout->addWidget(row);
    }

    const int popupWidth = width();
    const int popupHeight = 8 + count() * 34 + qMax(0, count() - 1) * 2;
    popup->setFixedSize(popupWidth, popupHeight);

    // 始终从输入框正下方 4px 处向下展开；仅当屏幕底部确实放不下时才向上翻转。
    QPoint globalPos = mapToGlobal(QPoint(0, height() + 4));
    QScreen *scr = screen();
    if (!scr) scr = QGuiApplication::screenAt(globalPos);
    if (!scr) scr = QGuiApplication::primaryScreen();
    if (scr) {
        const QRect avail = scr->availableGeometry();
        const int topAbove = mapToGlobal(QPoint(0, 0)).y() - 4 - popupHeight;
        if (globalPos.y() + popupHeight > avail.bottom() && topAbove >= avail.top()) {
            globalPos.setY(topAbove);
        }
        if (globalPos.x() + popupWidth > avail.right()) {
            globalPos.setX(avail.right() - popupWidth + 1);
        }
        if (globalPos.x() < avail.left()) {
            globalPos.setX(avail.left());
        }
    }

    popupWindow = popup;
    update();
    popup->move(globalPos);
    popup->show();
    popup->raise();
}

void YiukComboBox::hidePopup() {
    if (popupWindow) {
        QWidget *w = popupWindow;
        popupWindow = nullptr;
        w->close();
    }
    QComboBox::hidePopup();
    update();
}

void YiukComboBox::paintEvent(QPaintEvent *) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);

    const bool open = !popupWindow.isNull();
    QColor borderColor(0xcb, 0xd5, 0xe1);
    QColor fillColor(0xff, 0xff, 0xff);
    QColor textColor(0x18, 0x22, 0x30);

    if (!isEnabled()) {
        borderColor = QColor(0xe2, 0xe8, 0xf0);
        fillColor = QColor(0xf8, 0xfa, 0xfc);
        textColor = QColor(0x94, 0xa3, 0xb8);
    } else if (open || hasFocus()) {
        borderColor = QColor(0x14, 0x79, 0xed);
    } else if (underMouse()) {
        borderColor = QColor(0x94, 0xa3, 0xb8);
    }

    const QRectF box = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
    p.setPen(QPen(borderColor, 1.0));
    p.setBrush(fillColor);
    p.drawRoundedRect(box, 6.0, 6.0);

    QFont f = font();
    f.setPixelSize(14);
    p.setFont(f);
    p.setPen(textColor);
    const QRect textRect(12, 0, qMax(0, width() - 42), height());
    const QString elided = p.fontMetrics().elidedText(currentText(), Qt::ElideRight, textRect.width());
    p.drawText(textRect, Qt::AlignLeft | Qt::AlignVCenter, elided);

    const qreal cx = width() - 18.0;
    const qreal cy = height() / 2.0;
    QPainterPath chevron;
    if (open) {
        chevron.moveTo(cx - 4.2, cy + 2.0);
        chevron.lineTo(cx, cy - 2.2);
        chevron.lineTo(cx + 4.2, cy + 2.0);
    } else {
        chevron.moveTo(cx - 4.2, cy - 2.0);
        chevron.lineTo(cx, cy + 2.2);
        chevron.lineTo(cx + 4.2, cy - 2.0);
    }
    p.setPen(QPen(open ? QColor(0x14, 0x79, 0xed) : QColor(0x64, 0x74, 0x8b),
                  1.75, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p.setBrush(Qt::NoBrush);
    p.drawPath(chevron);
}
