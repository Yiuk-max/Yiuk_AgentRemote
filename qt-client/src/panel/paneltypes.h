#pragma once

#include <string>

namespace yiuk {

// 远程 Agent 在此设备上执行的每种操作都有对应类型
// 面板目前只用文字颜色区分类型（后续再支持 pi 的背景色块），因此类型决定边栏标签、强调色条和条目文字颜色
enum class Kind {
    Info,
    Session,
    Execute,
    Output,
    Error,
    Read,
    Download,
    Upload,
    Success,
};

struct Entry {
    Kind kind = Kind::Info;
    std::wstring time;  // "HH:MM:SS"，由父进程预先格式化
    std::wstring text;  // 可能包含 '\n'；面板会自行换行
};

// 父进程发送状态标记而非颜色："active" 对应绿色圆点，"pending" 对应琥珀色圆点，"closed" 和 "none" 使用弱化颜色
enum class SessionState {
    None,
    Active,
    Pending,
    Closed,
};

// 悬浮 Dock 会话进行中的边缘动态细线外观风格
enum class BorderStyle {
    None,        // 默认极简静态细边
    WhiteComet,  // 双白点顺时针旋转 + 递减白色尾迹细线
    Rainbow,     // 彩虹细线顺时针动态流转
};

inline BorderStyle ParseBorderStyle(const std::wstring& token) {
    if (token == L"none" || token == L"default" || token == L"off") return BorderStyle::None;
    if (token == L"rainbow") return BorderStyle::Rainbow;
    if (token == L"white_comet" || token == L"white") return BorderStyle::WhiteComet;
    return BorderStyle::WhiteComet;
}

struct PanelParams {
    std::wstring title = L"远程协助活动";
    std::wstring label;   // "Agent · 453 313 764"
    std::wstring status;  // "远程协助进行中"
    SessionState state = SessionState::None;
    BorderStyle borderStyle = BorderStyle::WhiteComet;
};

}  // namespace yiuk
