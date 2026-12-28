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

    // 0. 软件标题与口号
    {
        auto *hero = new QFrame;
        hero->setObjectName("settingsCard");
        auto *heroLayout = new QVBoxLayout(hero);
        heroLayout->setContentsMargins(20, 16, 20, 16);
        heroLayout->setSpacing(4);
        auto *brand = makeLabel(QStringLiteral("Yiuk Device Assist"),
                                "font-size: 20px; font-weight: 700; color: #182230;");
        auto *slogan = makeLabel(QStringLiteral("一个面向 Agent 的远控软件"),
                                 "font-size: 13.5px; color: #5f6d80;");
        heroLayout->addWidget(brand);
        heroLayout->addWidget(slogan);
        content->addWidget(hero);
    }

    // 1. 第一步：接入 AI 助手（MCP）
    {
        QVBoxLayout *c = nullptr;
        auto *card = makeDocSection("接入 AI 助手（MCP）", &c);
        c->addWidget(docText("点下面的按钮复制安装提示词，发给支持 MCP 的 AI 工具（如 Claude、Cursor 等），它会根据提示词里的软件安装位置、配置文件与文档说明（AGENTS.md、AGENT_GUIDE.md、platform-client.json）自动帮你配好。请不要把 yiuk-mcp.exe 单独挪走，保持它在软件安装目录里即可。"));

        auto *actions = new QHBoxLayout;
        actions->setContentsMargins(0, 2, 0, 0);
        actions->setSpacing(10);
        auto *copyMcpPrompt = makePrimaryButton("复制安装提示词", 36);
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

    // 2. 四步开始使用
    {
        QVBoxLayout *c = nullptr;
        auto *card = makeDocSection("四步开始使用", &c);
        c->setSpacing(6);
        c->addWidget(docStep("1.", "连接服务器：软件默认连向云端服务器 103.185.248.64:29564（全程加密），第一次连接时按提示信任证书就行。"));
        c->addWidget(docStep("2.", "连接 AI 工具：用上面复制的提示词或 JSON 完成配置，然后重启一下你的 AI 工具让它生效。"));
        c->addWidget(docStep("3.", "让 AI 连上电脑：把主页的「设备码」发给对方；如果只给设备码，每次连接时你需要在弹窗里点「批准」；如果连同「临时密码」一起给，对方就能直接连上不用再问。"));
        c->addWidget(docStep("4.", "随时看进度、随时停：连接后屏幕顶部中间会出现一条小悬浮栏，滚动显示 AI 正在做什么。如果 AI 超过 30 秒没操作会自动显示 thinking...；想立刻断开时，点悬浮栏右边的方块按钮就行；会话结束后 20 秒悬浮栏会自动收起关闭。"));
        content->addWidget(card);
    }

    // 3. 两种运行模式
    {
        QVBoxLayout *c = nullptr;
        auto *card = makeDocSection("两种运行模式", &c);
        c->setSpacing(6);
        c->addWidget(docStep("•", "远程模式（默认）：通过云端加密中转，适合帮别人或在另一台电脑上远程控制；没给临时密码时会弹窗等你批准。"));
        c->addWidget(docStep("•", "本地模式：在「设置 → 平台服务」里切换。软件会在本机启动服务（127.0.0.1:29564），适合只用 AI 操作自己这台电脑，连上时不再弹批准窗（需要你回答的问题仍会弹窗）。"));
        auto *note = makeLabel("切换模式后，软件会自动同步配置文件，不需要你手动改任何东西。",
                               "font-size: 12px; color: #5f6d80; padding-left: 26px;");
        note->setWordWrap(true);
        c->addWidget(note);
        content->addWidget(card);
    }

    // 4. 小技巧与常见问题
    {
        QVBoxLayout *c = nullptr;
        auto *card = makeDocSection("小技巧与常见问题", &c);
        c->setSpacing(6);
        c->addWidget(docStep("•", "悬浮栏怎么挪位置：按住黑色胶囊可在屏幕内拖动（不会滑出屏幕外），下次打开会自动记住；右键可重置回顶部居中或关闭。"));
        c->addWidget(docStep("•", "点了关闭窗口软件去哪了：默认会缩到右下角系统托盘继续运行，双击托盘图标就能重新打开；右键选「退出」才是真正关掉。"));
        c->addWidget(docStep("•", "AI 点不准某个软件：可以在「设置 → 软件交互规则」里，为那个软件单独指定优先用控件识别、OCR 文字识别还是截图坐标。"));
        c->addWidget(docStep("•", "注意保护隐私：本机身份数据存在程序目录的 data\\ 文件夹里，分享软件或打包时请不要把带有 identity.json 的文件夹发给别人。"));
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
