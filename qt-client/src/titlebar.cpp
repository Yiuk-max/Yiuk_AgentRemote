#include "titlebar.h"

#include "apphelpers.h"
#include "i18n.h"

#include <QHBoxLayout>
#include <QMouseEvent>
#include <QPushButton>
#include <QWindow>

TitleBar::TitleBar(QWidget *parent, const QString &title)
    : QWidget(parent), dialogMode(!title.isEmpty()) {
    setFixedHeight(dialogMode ? 40 : 42);
    setStyleSheet("background: transparent;");
    auto *layout = new QHBoxLayout(this);
    layout->setContentsMargins(dialogMode ? 16 : 12, 0, dialogMode ? 6 : 10, 0);
    layout->setSpacing(dialogMode ? 6 : 2);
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
    button->setIconSize(QSize(18, 18));
    button->setToolTip(tip);
    button->setCursor(Qt::PointingHandCursor);
    // 标题栏按钮不会获取键盘焦点，因此对话框仍会聚焦到首个实际输入项，而不是关闭图标
    button->setFocusPolicy(Qt::NoFocus);
    // Window buttons must never become a dialog's implicit default action:
    // pressing Enter in a dialog should never close it behind the user's back.
    button->setAutoDefault(false);
    button->setDefault(false);
    button->setFixedSize(34, 28);
    button->setStyleSheet(kind == "close"
        ? "QPushButton { border: 0; border-radius: 8px; background: transparent; padding: 0; min-width: 0; } QPushButton:hover { background: #e81123; border-radius: 8px; }"
        : "QPushButton { border: 0; border-radius: 8px; background: transparent; padding: 0; min-width: 0; } QPushButton:hover { background: #edf1f5; border-radius: 8px; }");
    return button;
}
