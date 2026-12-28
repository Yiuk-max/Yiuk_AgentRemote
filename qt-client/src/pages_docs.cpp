#include "mainwindow.h"

#include <QPlainTextEdit>

namespace {

QFrame *makeDocSection(const QString &title, QVBoxLayout **outLayout) {
    auto *card = new QFrame;
    card->setObjectName("settingsCard");
    auto *layout = new QVBoxLayout(card);
    layout->setContentsMargins(18, 14, 18, 14);
    layout->setSpacing(8);
    auto *heading = makeLabel(title, "font-size: 15px; font-weight: 650; color: #263446;");
    heading->setWordWrap(true);
    layout->addWidget(heading);
    *outLayout = layout;
    return card;
}

QLabel *docText(const QString &text) {
    auto *label = makeLabel(text, "font-size: 13px; color: #334155;");
    label->setWordWrap(true);
    label->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    label->setMinimumWidth(0);
    label->setTextInteractionFlags(Qt::TextSelectableByMouse);
    return label;
}

QWidget *docStep(const QString &index, const QString &text) {
    auto *row = new QWidget;
    auto *layout = new QHBoxLayout(row);
    layout->setContentsMargins(0, 1, 0, 1);
    layout->setSpacing(8);
    auto *num = makeLabel(index, "font-size: 13px; font-weight: 650; color: #1479ed;");
    num->setFixedWidth(18);
    num->setAlignment(Qt::AlignTop | Qt::AlignLeft);
    layout->addWidget(num, 0, Qt::AlignTop);
    layout->addWidget(docText(text), 1);
    return row;
}

}  // namespace


QWidget *MainWindow::createDocsPage() {
    QVBoxLayout *layout = nullptr;
    docsPage = pageShell("使用文档", QString(), &layout);
    layout->setContentsMargins(42, 16, 42, 12);

    auto *scroll = new QScrollArea;
    scroll->setObjectName("settingsScroll");
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);

    auto *container = new QWidget;
    container->setMinimumWidth(0);
    auto *content = new QVBoxLayout(container);
    content->setContentsMargins(0, 0, 10, 12);
    content->setSpacing(10);
    scroll->setWidget(container);
    layout->addWidget(scroll, 1);

    const QString mcpExeJson = QDir::fromNativeSeparators(mcpExecutablePath());
    const QString mcpJson = QStringLiteral(
        "{\n"
        "  \"mcpServers\": {\n"
        "    \"yiuk\": { \"command\": \"%1\", \"args\": [] }\n"
        "  }\n"
        "}").arg(mcpExeJson);

    // 1. Agent / MCP 接入
    {
        QVBoxLayout *c = nullptr;
        auto *card = makeDocSection("Agent / MCP 接入", &c);
        c->addWidget(docText("复制提示词发给支持 MCP 的 Agent，按提示完成注册。请保持 yiuk-mcp.exe 在软件安装目录，不要单独复制。"));

        auto *actions = new QHBoxLayout;
        actions->setContentsMargins(0, 2, 0, 0);
        actions->setSpacing(10);
        auto *copyMcpPrompt = makePrimaryButton("复制 MCP 安装提示词", 36);
        copyMcpPrompt->setIcon(glyphIcon(Glyph::Copy));
        copyMcpPrompt->setIconSize(QSize(16, 16));
        actions->addWidget(copyMcpPrompt);

        auto *copyJson = makeButton("复制 JSON 配置");
        copyJson->setFixedHeight(36);
        actions->addWidget(copyJson);
        actions->addStretch();
        c->addLayout(actions);

        // 使用只读 QPlainTextEdit 展示含长路径的 JSON，避免长路径撑宽外层卡片或超出页面宽度
        auto *code = new QPlainTextEdit(mcpJson);
        code->setReadOnly(true);
        code->setLineWrapMode(QPlainTextEdit::NoWrap);
        code->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
        code->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        code->setFixedHeight(104);
        code->setMinimumWidth(0);
        code->setStyleSheet(
            "QPlainTextEdit { font-family: Consolas, monospace; font-size: 12px; color: #182230; "
            "background: #f5f7fa; border: 1px solid #e1e7ef; border-radius: 6px; padding: 8px 10px; }");
        c->addWidget(code);

        connect(copyMcpPrompt, &QPushButton::clicked, this, [this] { copyMcpSetupPrompt(); });
        connect(copyJson, &QPushButton::clicked, this, [this, mcpJson] {
            copyToClipboard(mcpJson, "MCP JSON 配置已复制");
        });
        content->addWidget(card);
    }

    // 2. 快速开始
    {
        QVBoxLayout *c = nullptr;
        auto *card = makeDocSection("快速开始", &c);
        c->setSpacing(6);
        c->addWidget(docStep("1.", "连接平台：默认使用远程服务器 103.185.248.64:29564（TLS），首次连接按提示信任证书即可。"));
        c->addWidget(docStep("2.", "注册 MCP：使用上方提示词或 JSON 配置 Agent，完成后重启或重新加载 Agent。"));
        c->addWidget(docStep("3.", "发起会话：把主页的「设备码」交给协助者；同时提供「临时密码」可直接连接，否则需本机弹窗批准。"));
        c->addWidget(docStep("4.", "实时查看与终止：会话开始后桌面底部出现悬浮栏，新命令向上顶出旧命令；连点两次「终止会话」即可结束。"));
        content->addWidget(card);
    }

    // 3. 运行模式
    {
        QVBoxLayout *c = nullptr;
        auto *card = makeDocSection("运行模式", &c);
        c->setSpacing(6);
        c->addWidget(docStep("•", "远程模式（默认）：TLS 加密，适合跨设备协助；无有效临时密码时需本机人工批准。"));
        c->addWidget(docStep("•", "本地模式：在「设置 → 平台服务」切换，自动启动本机服务（127.0.0.1:29564），跳过会话审批弹窗；ask_user 仍会弹窗提问。"));
        auto *note = makeLabel("切换模式时客户端会自动更新 platform-client.json，无需手动修改。",
                               "font-size: 12px; color: #5f6d80; padding-left: 26px;");
        note->setWordWrap(true);
        c->addWidget(note);
        content->addWidget(card);
    }

    // 4. 常见问题
    {
        QVBoxLayout *c = nullptr;
        auto *card = makeDocSection("悬浮栏与常见问题", &c);
        c->setSpacing(6);
        c->addWidget(docStep("•", "悬浮栏：按住空白处拖动位置（自动记忆），右键可重置到底部居中或关闭。"));
        c->addWidget(docStep("•", "关闭主窗口：默认最小化到系统托盘，双击托盘图标恢复，右键选「退出」才会关闭。"));
        c->addWidget(docStep("•", "识别不准：在「设置 → 软件交互规则」为指定 exe 选择控件优先、OCR 或截图坐标。"));
        c->addWidget(docStep("•", "数据安全：运行数据保存在程序目录 data\\ 下，请勿转发包含 identity.json 的目录。"));
        content->addWidget(card);
    }

    content->addStretch();
    return docsPage;
}


QWidget *MainWindow::createSessionsPage() {
    QVBoxLayout *layout = nullptr;
    sessionsPage = pageShell("会话记录", QString(), &layout);
    auto *scroll = new QScrollArea;
    scroll->setObjectName("sessionsScroll");
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto *container = new QWidget;
    sessionsListLayout = new QVBoxLayout(container);
    sessionsListLayout->setContentsMargins(0, 0, 0, 0);
    sessionsListLayout->setSpacing(8);
    scroll->setWidget(container);
    layout->addWidget(scroll, 1);
    refreshSessionsPage();
    return sessionsPage;
}
