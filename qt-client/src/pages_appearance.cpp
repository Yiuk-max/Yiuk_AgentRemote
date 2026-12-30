#include "mainwindow.h"

#include <QElapsedTimer>
#include <QEnterEvent>
#include <QHideEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QShowEvent>
#include <QTimer>

#include <algorithm>
#include <cmath>
#include <functional>

namespace {

constexpr const char *kDockBorderStyleKey = "ui/dockBorderStyle";
constexpr double kPreviewPi = 3.14159265358979323846;
constexpr double kWhiteCometPeriodMs = 2800.0;
constexpr double kRainbowPeriodMs = 2800.0;

QString normalizeBorderStyle(const QString &style) {
    if (style == QLatin1String("rainbow")) return QStringLiteral("rainbow");
    if (style == QLatin1String("none")) return QStringLiteral("none");
    return QStringLiteral("white_comet");
}

QPointF samplePillPerimeter(const QRectF &rect, qreal radius, double s) {
    s -= std::floor(s);
    const qreal w = std::max<qreal>(0.0, rect.width());
    const qreal h = std::max<qreal>(0.0, rect.height());
    const qreal r = std::min(radius, std::min(w, h) * 0.5);
    const qreal straight = std::max<qreal>(0.0, w - 2.0 * r);
    const qreal arc = kPreviewPi * r;
    const qreal perimeter = 2.0 * straight + 2.0 * arc;
    if (perimeter <= 1e-4) return rect.center();

    qreal d = s * perimeter;
    const qreal cy = rect.center().y();

    // 1. 顶部直边：左 -> 右（顺时针）
    if (d < straight) {
        return QPointF(rect.left() + r + d, rect.top());
    }
    d -= straight;

    // 2. 右侧半圆：-pi/2 -> +pi/2（顺时针）
    if (d < arc) {
        const qreal angle = -kPreviewPi * 0.5 + (r > 1e-4 ? (d / r) : 0.0);
        return QPointF((rect.right() - r) + r * std::cos(angle), cy + r * std::sin(angle));
    }
    d -= arc;

    // 3. 底部直边：右 -> 左（顺时针）
    if (d < straight) {
        return QPointF(rect.right() - r - d, rect.bottom());
    }
    d -= straight;

    // 4. 左侧半圆：+pi/2 -> +3*pi/2（顺时针）
    const qreal angle = kPreviewPi * 0.5 + (r > 1e-4 ? (d / r) : 0.0);
    return QPointF((rect.left() + r) + r * std::cos(angle), cy + r * std::sin(angle));
}

QColor hsvColor(double hue, double sat, double val, double alpha) {
    hue -= std::floor(hue);
    return QColor::fromHsvF(static_cast<float>(hue), static_cast<float>(sat),
                            static_cast<float>(val),
                            static_cast<float>(std::clamp(alpha, 0.0, 1.0)));
}

void drawBorderStyleOnPill(QPainter &painter, const QRectF &pillRect, const QString &style,
                           double phase, qreal scaleFactor, qreal insetScale = 0.95) {
    const qreal inset = std::max<qreal>(0.9, insetScale * scaleFactor);
    const QRectF edgeRect = pillRect.adjusted(inset, inset, -inset, -inset);
    const qreal r = edgeRect.height() * 0.5;

    if (style == QLatin1String("none")) {
        painter.setBrush(Qt::NoBrush);
        painter.setPen(QPen(QColor(255, 255, 255, 18), 1.0));
        painter.drawRoundedRect(edgeRect, r, r);
        return;
    }

    // 极轻底轨，保持胶囊边缘在暗段也清晰可辨
    painter.setBrush(Qt::NoBrush);
    painter.setPen(QPen(QColor(255, 255, 255, 22), 1.0));
    painter.drawRoundedRect(edgeRect, r, r);

    if (style == QLatin1String("white_comet")) {
        constexpr double kTrailLen = 0.42;
        constexpr int kTrailSteps = 56;
        constexpr double kPeakT = 0.88;
        for (int comet = 0; comet < 2; ++comet) {
            const double headS = phase + 0.5 * static_cast<double>(comet);
            for (int pass = 0; pass < 2; ++pass) {
                for (int i = 0; i < kTrailSteps; ++i) {
                    const double t0 = static_cast<double>(i) / static_cast<double>(kTrailSteps);
                    const double t1 = static_cast<double>(i + 1) / static_cast<double>(kTrailSteps);
                    const double tm = 0.5 * (t0 + t1);
                    const double s0 = headS - kTrailLen * (1.0 - t0);
                    const double s1 = headS - kTrailLen * (1.0 - t1);

                    double env = 0.0;
                    if (tm <= kPeakT) {
                        const double u = tm / kPeakT;
                        env = u * u * (0.25 + 0.75 * u);
                    } else {
                        const double v = (1.0 - tm) / (1.0 - kPeakT);
                        env = std::sin(v * kPreviewPi * 0.5);
                    }
                    const double passAlpha = (pass == 0) ? 0.18 : 0.94;
                    const int alpha = qBound(0, static_cast<int>(std::lround(env * passAlpha * 255.0)), 255);
                    if (alpha <= 1) continue;

                    const QPointF p0 = samplePillPerimeter(edgeRect, r, s0);
                    const QPointF p1 = samplePillPerimeter(edgeRect, r, s1);
                    const qreal strokeW = (pass == 0 ? 2.4 : (0.60 + 0.68 * env)) * scaleFactor;
                    painter.setPen(QPen(QColor(255, 255, 255, alpha), strokeW, Qt::SolidLine, Qt::RoundCap));
                    painter.drawLine(p0, p1);
                }
            }
        }
        return;
    }

    if (style == QLatin1String("rainbow")) {
        constexpr int kRainbowSteps = 96;
        for (int pass = 0; pass < 2; ++pass) {
            const qreal strokeW = (pass == 0 ? 2.4 : 1.25) * scaleFactor;
            const double passAlpha = (pass == 0) ? 0.14 : 0.92;
            for (int i = 0; i < kRainbowSteps; ++i) {
                const double s0 = static_cast<double>(i) / static_cast<double>(kRainbowSteps);
                const double s1 = static_cast<double>(i + 1) / static_cast<double>(kRainbowSteps);
                const double sm = 0.5 * (s0 + s1);
                const double hue = sm - phase;
                const double shimmer = 0.78 + 0.22 * (0.5 + 0.5 * std::cos(4.0 * kPreviewPi * (sm - phase)));
                const QPointF p0 = samplePillPerimeter(edgeRect, r, s0);
                const QPointF p1 = samplePillPerimeter(edgeRect, r, s1);
                painter.setPen(QPen(hsvColor(hue, 0.84, 1.0, passAlpha * shimmer),
                                    strokeW, Qt::SolidLine, Qt::RoundCap));
                painter.drawLine(p0, p1);
            }
        }
    }
}

// 简洁无边框大预览区：居中 1.26x 实景呈现纯黑胶囊与会话中顺时针边缘细线
class DockPreviewWidget final : public QWidget {
public:
    explicit DockPreviewWidget(const QString &initialStyle, QWidget *parent = nullptr)
        : QWidget(parent), borderStyle(normalizeBorderStyle(initialStyle)) {
        setFixedHeight(156);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        clock.start();
        timer = new QTimer(this);
        timer->setTimerType(Qt::PreciseTimer);
        timer->setInterval(16);
        connect(timer, &QTimer::timeout, this, [this] { update(); });
    }

    void setStyleToken(const QString &style) {
        const QString normalized = normalizeBorderStyle(style);
        if (borderStyle == normalized) return;
        borderStyle = normalized;
        clock.restart();
        syncTimerState();
        update();
    }

protected:
    void showEvent(QShowEvent *event) override {
        QWidget::showEvent(event);
        syncTimerState();
    }

    void hideEvent(QHideEvent *event) override {
        QWidget::hideEvent(event);
        if (timer) timer->stop();
    }

    void paintEvent(QPaintEvent *) override {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);
        painter.setRenderHint(QPainter::TextAntialiasing, true);

        // 纯净浅灰圆角舞台，无外框线
        const QRectF stageRect = QRectF(rect());
        painter.setPen(Qt::NoPen);
        painter.setBrush(QColor(QStringLiteral("#f5f7fa")));
        painter.drawRoundedRect(stageRect, 14.0, 14.0);

        // 1.26x 居中展示真实比例悬浮 Dock 胶囊
        constexpr qreal kScale = 1.26;
        const qreal pillW = 186.0 * kScale;
        const qreal pillH = 36.0 * kScale;
        const qreal pillR = pillH * 0.5;
        const QRectF pillRect((width() - pillW) * 0.5, (height() - pillH) * 0.5 - 2.0, pillW, pillH);

        // 柔和贴底阴影
        for (int i = 4; i >= 1; --i) {
            const qreal sp = i * 1.6;
            const qreal drop = i * 1.1;
            painter.setBrush(QColor(0, 0, 0, (5 - i) * 10));
            painter.drawRoundedRect(
                pillRect.adjusted(-sp, -sp * 0.3 + drop, sp, sp * 0.8 + drop),
                pillR + sp, pillR + sp);
        }

        // 与真实 panelwindow.cpp 一致的纯黑 #141414 胶囊底色
        painter.setBrush(QColor(20, 20, 20));
        painter.drawRoundedRect(pillRect, pillR, pillR);

        // 会话进行中的顺时针边缘动态细线
        const double elapsedMs = static_cast<double>(clock.elapsed());
        const double periodMs = (borderStyle == QLatin1String("rainbow")) ? kRainbowPeriodMs : kWhiteCometPeriodMs;
        const double phase = std::fmod(elapsedMs / periodMs, 1.0);
        drawBorderStyleOnPill(painter, pillRect, borderStyle, phase, kScale, 1.05);

        // 模拟会话中动作文本
        const qreal stopD = 22.0 * kScale;
        const qreal stopRightMargin = 7.5 * kScale;
        const QRectF stopRect(pillRect.right() - stopRightMargin - stopD,
                              pillRect.center().y() - stopD * 0.5,
                              stopD, stopD);
        const qreal dividerX = stopRect.left() - 6.5 * kScale;
        const QRectF textRect(pillRect.left() + 16.0 * kScale, pillRect.top(),
                              dividerX - pillRect.left() - 22.0 * kScale, pillRect.height());

        QFont feedFont = font();
        feedFont.setFamily(QStringLiteral("Microsoft YaHei UI"));
        feedFont.setPixelSize(static_cast<int>(std::lround(12.2 * kScale)));
        painter.setFont(feedFont);
        painter.setPen(QColor(244, 245, 246));
        painter.drawText(textRect, Qt::AlignVCenter | Qt::AlignLeft, QStringLiteral("click 842, 416"));

        // 低对比度竖向分隔线
        const qreal divH = 15.0 * kScale;
        painter.setPen(QPen(QColor(255, 255, 255, 31), 1.0, Qt::SolidLine, Qt::RoundCap));
        painter.drawLine(QPointF(dividerX, pillRect.center().y() - divH * 0.5),
                         QPointF(dividerX, pillRect.center().y() + divH * 0.5));

        // 圆中有方急停按钮
        painter.setPen(Qt::NoPen);
        painter.setBrush(QColor(40, 40, 42));
        painter.drawEllipse(stopRect);
        const qreal halfSq = 3.6 * kScale;
        const QRectF sqRect(stopRect.center().x() - halfSq, stopRect.center().y() - halfSq,
                            halfSq * 2.0, halfSq * 2.0);
        painter.setBrush(QColor(206, 206, 208));
        painter.drawRoundedRect(sqRect, 1.4 * kScale, 1.4 * kScale);

        // 右下角极轻状态标注
        QFont badgeFont = font();
        badgeFont.setPixelSize(11);
        painter.setFont(badgeFont);
        painter.setPen(QColor(QStringLiteral("#8894a6")));
        const QString caption = (borderStyle == QLatin1String("none"))
            ? yiuk::i18n::text(QStringLiteral("静默样式"), QStringLiteral("Static style"))
            : yiuk::i18n::text(QStringLiteral("会话中顺时针旋转"), QStringLiteral("Rotates clockwise in session"));
        painter.drawText(stageRect.adjusted(16, 0, -16, -11), Qt::AlignRight | Qt::AlignBottom, caption);
    }

private:
    void syncTimerState() {
        if (!timer) return;
        const bool shouldRun = isVisible() && borderStyle != QLatin1String("none");
        if (shouldRun && !timer->isActive()) timer->start();
        else if (!shouldRun && timer->isActive()) timer->stop();
    }

    QString borderStyle;
    QElapsedTimer clock;
    QTimer *timer = nullptr;
};

// 选项卡片内的迷你胶囊缩略图示（内缩边距确保白点与细线完整落在纯黑胶囊上）
class DockSwatchWidget final : public QWidget {
public:
    explicit DockSwatchWidget(const QString &styleToken, QWidget *parent = nullptr)
        : QWidget(parent), style(normalizeBorderStyle(styleToken)) {
        setFixedSize(88, 26);
        setAttribute(Qt::WA_TransparentForMouseEvents, true);
    }

protected:
    void paintEvent(QPaintEvent *) override {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing, true);
        const QRectF pillRect(1.0, 2.0, width() - 2.0, height() - 4.0);
        const qreal r = pillRect.height() * 0.5;
        painter.setPen(Qt::NoPen);
        painter.setBrush(QColor(20, 20, 20));
        painter.drawRoundedRect(pillRect, r, r);
        drawBorderStyleOnPill(painter, pillRect, style, 0.22, 0.85, 1.9);
    }

private:
    QString style;
};

// 极简单选卡片：未选中采用无边框浅灰面，仅选中项用一条克制蓝边标示；严格使用 #dockOptionCard 选择器避免波及子 QLabel
class DockOptionCard final : public QFrame {
public:
    DockOptionCard(const QString &tokenValue, const QString &title, const QString &description,
                   std::function<void(const QString &)> onSelected, QWidget *parent = nullptr)
        : QFrame(parent), token(tokenValue), selectCallback(std::move(onSelected)) {
        setObjectName(QStringLiteral("dockOptionCard"));
        setCursor(Qt::PointingHandCursor);
        setMinimumHeight(112);

        auto *layout = new QVBoxLayout(this);
        layout->setContentsMargins(16, 15, 16, 15);
        layout->setSpacing(8);

        layout->addWidget(new DockSwatchWidget(token, this), 0, Qt::AlignLeft);
        layout->addSpacing(2);

        titleLabel = makeLabel(title, QStringLiteral("border: none; background: transparent; font-size: 14px; font-weight: 650; color: #182230;"));
        titleLabel->setAttribute(Qt::WA_TransparentForMouseEvents, true);
        layout->addWidget(titleLabel);

        auto *descLabel = makeLabel(description, QStringLiteral("border: none; background: transparent; font-size: 12px; color: #687588;"));
        descLabel->setWordWrap(true);
        descLabel->setAttribute(Qt::WA_TransparentForMouseEvents, true);
        layout->addWidget(descLabel);
        layout->addStretch();

        setSelected(false);
    }

    QString styleToken() const { return token; }

    void setSelected(bool value) {
        selected = value;
        updateVisualStyle();
    }

protected:
    void enterEvent(QEnterEvent *event) override {
        hovered = true;
        updateVisualStyle();
        QFrame::enterEvent(event);
    }

    void leaveEvent(QEvent *event) override {
        hovered = false;
        updateVisualStyle();
        QFrame::leaveEvent(event);
    }

    void mouseReleaseEvent(QMouseEvent *event) override {
        if (event->button() == Qt::LeftButton && rect().contains(event->pos()) && selectCallback) {
            selectCallback(token);
        }
        QFrame::mouseReleaseEvent(event);
    }

private:
    void updateVisualStyle() {
        if (selected) {
            setStyleSheet(QStringLiteral(
                "QFrame#dockOptionCard { background: #f2f7ff; border: 1.5px solid #1479ed; border-radius: 12px; }"));
            titleLabel->setStyleSheet(QStringLiteral(
                "border: none; background: transparent; font-size: 14px; font-weight: 650; color: #126fe0;"));
        } else if (hovered) {
            setStyleSheet(QStringLiteral(
                "QFrame#dockOptionCard { background: #eef2f7; border: 1.5px solid transparent; border-radius: 12px; }"));
            titleLabel->setStyleSheet(QStringLiteral(
                "border: none; background: transparent; font-size: 14px; font-weight: 650; color: #182230;"));
        } else {
            setStyleSheet(QStringLiteral(
                "QFrame#dockOptionCard { background: #f5f7fa; border: 1.5px solid transparent; border-radius: 12px; }"));
            titleLabel->setStyleSheet(QStringLiteral(
                "border: none; background: transparent; font-size: 14px; font-weight: 650; color: #182230;"));
        }
    }

    QString token;
    bool selected = false;
    bool hovered = false;
    QLabel *titleLabel = nullptr;
    std::function<void(const QString &)> selectCallback;
};

QString dockBorderStyleDisplayName(const QString &style) {
    if (style == QLatin1String("rainbow")) {
        return yiuk::i18n::text(QStringLiteral("彩虹细线"), QStringLiteral("Rainbow Edge"));
    }
    if (style == QLatin1String("none")) {
        return yiuk::i18n::text(QStringLiteral("默认极简"), QStringLiteral("Default Minimal"));
    }
    return yiuk::i18n::text(QStringLiteral("白色流光"), QStringLiteral("White Stream"));
}

}  // namespace

void MainWindow::loadAppearanceConfig() {
    QSettings settings;
    dockBorderStyle = normalizeBorderStyle(
        settings.value(QString::fromLatin1(kDockBorderStyleKey), QStringLiteral("white_comet")).toString());
}

void MainWindow::setDockBorderStyle(const QString &style) {
    const QString normalized = normalizeBorderStyle(style);
    dockBorderStyle = normalized;

    QSettings settings;
    settings.setValue(QString::fromLatin1(kDockBorderStyleKey), dockBorderStyle);
    settings.sync();

    if (activityPanel) {
        activityPanel->setBorderStyle(dockBorderStyle);
    }
}

QWidget *MainWindow::createAppearancePage() {
    QVBoxLayout *layout = nullptr;
    appearancePage = pageShell(yiuk::i18n::text(QStringLiteral("外观"), QStringLiteral("Appearance")), QString(), &layout);
    layout->setContentsMargins(57, 22, 57, 22);

    auto *sectionRow = new QHBoxLayout;
    sectionRow->setContentsMargins(0, 4, 0, 0);
    sectionRow->setSpacing(10);
    sectionRow->addWidget(makeLabel(
        yiuk::i18n::text(QStringLiteral("悬浮 Dock"), QStringLiteral("Floating Dock")),
        QStringLiteral("font-size: 15px; font-weight: 650; color: #263446;")));
    sectionRow->addStretch();
    sectionRow->addWidget(makeLabel(
        yiuk::i18n::text(QStringLiteral("仅在远程会话进行中触发"), QStringLiteral("Active during remote sessions only")),
        QStringLiteral("font-size: 12px; color: #8490a0;")));
    layout->addLayout(sectionRow);
    layout->addSpacing(12);

    auto *preview = new DockPreviewWidget(dockBorderStyle, appearancePage);
    layout->addWidget(preview);
    layout->addSpacing(16);

    auto *optionsRow = new QHBoxLayout;
    optionsRow->setContentsMargins(0, 0, 0, 0);
    optionsRow->setSpacing(14);

    auto cards = QSharedPointer<QVector<DockOptionCard *>>::create();
    const auto applySelection = [this, preview, cards](const QString &selectedStyle) {
        const QString normalized = normalizeBorderStyle(selectedStyle);
        const bool changed = (dockBorderStyle != normalized);
        setDockBorderStyle(normalized);
        preview->setStyleToken(dockBorderStyle);
        for (DockOptionCard *card : *cards) {
            if (card) card->setSelected(card->styleToken() == dockBorderStyle);
        }
        if (changed) {
            showStatusMessage(yiuk::i18n::text(
                QStringLiteral("已切换悬浮 Dock 外观：%1"),
                QStringLiteral("Floating Dock appearance switched to %1"))
                .arg(dockBorderStyleDisplayName(dockBorderStyle)), 2400);
        }
    };

    auto *whiteCard = new DockOptionCard(
        QStringLiteral("white_comet"),
        yiuk::i18n::text(QStringLiteral("白色流光"), QStringLiteral("White Stream")),
        yiuk::i18n::text(QStringLiteral("双道白光渐变沿边缘流转"),
                         QStringLiteral("Smooth white gradient streams")),
        applySelection, appearancePage);
    auto *rainbowCard = new DockOptionCard(
        QStringLiteral("rainbow"),
        yiuk::i18n::text(QStringLiteral("彩虹细线"), QStringLiteral("Rainbow Edge")),
        yiuk::i18n::text(QStringLiteral("彩虹细线沿边缘动态流转"),
                         QStringLiteral("Rainbow edge flows clockwise")),
        applySelection, appearancePage);
    auto *noneCard = new DockOptionCard(
        QStringLiteral("none"),
        yiuk::i18n::text(QStringLiteral("默认极简"), QStringLiteral("Default Minimal")),
        yiuk::i18n::text(QStringLiteral("无动态光效，纯黑极简边框"),
                         QStringLiteral("Quiet minimal obsidian border")),
        applySelection, appearancePage);

    cards->append(whiteCard);
    cards->append(rainbowCard);
    cards->append(noneCard);
    for (DockOptionCard *card : *cards) {
        card->setSelected(card->styleToken() == dockBorderStyle);
        optionsRow->addWidget(card, 1);
    }

    layout->addLayout(optionsRow);
    layout->addStretch(1);
    return appearancePage;
}
