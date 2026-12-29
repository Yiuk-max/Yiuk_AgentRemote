#include "titlebar.h"

#include "apphelpers.h"
#include "i18n.h"

#include <QEvent>
#include <QHBoxLayout>
#include <QMouseEvent>
#include <QPushButton>
#include <QWindow>

namespace {

QIcon closeWhiteIcon() {
    QIcon icon;
    for (const int size : {16, 20, 24, 32}) {
        icon.addPixmap(glyphPixmap(Glyph::Close, QColor("#ffffff"), size));
    }
    return icon;
}

}  // namespace

TitleBar::TitleBar(QWidget *parent, const QString &title)
    : QWidget(parent), dialogMode(!title.isEmpty()) {
    setFixedHeight(dialogMode ? 40 : 42);
    setObjectName(QStringLiteral("titleBar"));
    // 仅作用于标题栏自身，避免透明背景向下级联到工具提示弹窗
    setStyleSheet(QStringLiteral("QWidget#titleBar { background: transparent; }"));
    auto *layout = new QHBoxLayout(this);
    layout->setContentsMargins(dialogMode ? 16 : 12, 0, dialogMode ? 8 : 10, 0);
    layout->setSpacing(6);
    if (dialogMode) {
        // 字体层级与页面标题一致，但小于窗口品牌标签；关闭按钮复用主窗口的图标
        layout->addWidget(makeLabel(title, "font-size: 13px; font-weight: 600; color: #263446;"));
        layout->addStretch();
    } else {
        layout->addStretch();
    }
    auto *minimize = windowButton(Glyph::Minimize, "minimize", yiuk::i18n::text(QStringLiteral("最小化"), QStringLiteral("Minimize")));
    auto *maximize = windowButton(Glyph::Maximize, "maximize", yiuk::i18n::text(QStringLiteral("最大化"), QStringLiteral("Maximize")));
    auto *close = windowButton(Glyph::Close, "close", yiuk::i18n::text(QStringLiteral("关闭"), QStringLiteral("Close")));
    closeButton = close;
    closeButton->installEventFilter(this);
    layout->addWidget(minimize);
    layout->addWidget(maximize);
    layout->addWidget(close);
    minimize->setVisible(!dialogMode);
    maximize->setVisible(!dialogMode);
    connect(minimize, &QPushButton::clicked, this, [this] { window()->hide(); });
    connect(maximize, &QPushButton::clicked, this, [this] {
        window()->isMaximized() ? window()->showNormal() : window()->showMaximized();
    });
    connect(close, &QPushButton::clicked, this, [this] { window()->close(); });
}

bool TitleBar::eventFilter(QObject *watched, QEvent *event) {
    if (watched == closeButton && closeButton) {
        if (event->type() == QEvent::Enter) {
            closeButton->setIcon(closeWhiteIcon());
        } else if (event->type() == QEvent::Leave || event->type() == QEvent::Hide) {
            closeButton->setIcon(glyphIcon(Glyph::Close));
        }
    }
    return QWidget::eventFilter(watched, event);
}

void TitleBar::mousePressEvent(QMouseEvent *event) {
    if (event->button() == Qt::LeftButton && window()->windowHandle())
        window()->windowHandle()->startSystemMove();
    QWidget::mousePressEvent(event);
}

void TitleBar::mouseDoubleClickEvent(QMouseEvent *event) {
    // 对话框不可最大化；双击切换最大化状态仅适用于主窗口
    if (event->button() == Qt::LeftButton && !dialogMode)
        window()->isMaximized() ? window()->showNormal() : window()->showMaximized();
    QWidget::mouseDoubleClickEvent(event);
}

QPushButton *TitleBar::windowButton(Glyph glyph, const QString &kind, const QString &tip) {
    auto *button = new QPushButton;
    button->setObjectName("window" + kind);
    button->setIcon(glyphIcon(glyph));
    button->setIconSize(QSize(16, 16));
    button->setToolTip(tip);
    button->setCursor(Qt::PointingHandCursor);
    // 标题栏按钮不会获取键盘焦点，因此对话框仍会聚焦到首个实际输入项，而不是关闭图标
    button->setFocusPolicy(Qt::NoFocus);
    // Window buttons must never become a dialog's implicit default action:
    // pressing Enter in a dialog should never close it behind the user's back.
    button->setAutoDefault(false);
    button->setDefault(false);
    // 30x30 苹果圆角正方形（圆角约 27%），QSS 显式锁定宽高避免 min-width: 0 导致被布局压成竖胶囊
    button->setFixedSize(30, 30);
    button->setStyleSheet(kind == "close"
        ? "QPushButton { border: 0; border-radius: 8px; background: transparent; padding: 0; margin: 0; min-width: 30px; max-width: 30px; min-height: 30px; max-height: 30px; } "
          "QPushButton:hover { background: #e81123; border-radius: 8px; } "
          "QPushButton:pressed { background: #c50f1f; border-radius: 8px; }"
        : "QPushButton { border: 0; border-radius: 8px; background: transparent; padding: 0; margin: 0; min-width: 30px; max-width: 30px; min-height: 30px; max-height: 30px; } "
          "QPushButton:hover { background: #e1e8f0; border-radius: 8px; } "
          "QPushButton:pressed { background: #cfd8e4; border-radius: 8px; }");
    return button;
}
