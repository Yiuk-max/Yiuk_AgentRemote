// No keyboard, pointer, foreground changes or external applications. UIA targets only this fixture.
#include "vision/visionservice.h"
#include <QGuiApplication>
#include <QFileInfo>
#include "vision/windowimage.h"
#include <QJsonArray>
#include <QJsonDocument>
#include <cstdio>
#include <future>
#include <thread>
#include <windows.h>

using namespace yiuk::vision;
namespace {
std::atomic_int clicks{0}, wheelY{0}, wheelX{0};
LRESULT CALLBACK fixture(HWND window, UINT msg, WPARAM w, LPARAM l) {
    if (msg == WM_COMMAND && HIWORD(w) == BN_CLICKED) clicks += LOWORD(w) == 102 ? 1 : 100;
    if (msg == WM_MOUSEWHEEL) { wheelY += GET_WHEEL_DELTA_WPARAM(w); return 0; }
    if (msg == WM_MOUSEHWHEEL) { wheelX += GET_WHEEL_DELTA_WPARAM(w); return 0; }
    if (msg == WM_DESTROY) PostQuitMessage(0);
    return DefWindowProcW(window, msg, w, l);
}

void createFixture(std::promise<HWND> ready) {
    WNDCLASSW wc{};
    wc.lpfnWndProc = fixture;
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"YiukWindowControlsFixture";
    RegisterClassW(&wc);
    HWND win = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, wc.lpszClassName, L"Yiuk UIA test",
                              WS_POPUP, 20, 20, 360, 220, nullptr, nullptr, wc.hInstance, nullptr);
    if (win) {
        auto child = [&](const wchar_t *type, const wchar_t *name, DWORD style, int y, int id) {
            return CreateWindowExW(0, type, name, WS_CHILD | WS_VISIBLE | style, 8, y, 210, 28, win,
                                   reinterpret_cast<HMENU>(quintptr(id)), wc.hInstance, nullptr);
        };
        child(L"BUTTON", L"Save", BS_PUSHBUTTON, 8, 101);
        child(L"BUTTON", L"Save", BS_PUSHBUTTON, 42, 102);
        child(L"EDIT", L"", ES_AUTOHSCROLL, 76, 103);
        child(L"EDIT", L"private-marker", ES_PASSWORD, 110, 104);
        child(L"EDIT", L"", ES_READONLY, 144, 105);
        child(L"BUTTON", L"Disabled", WS_DISABLED, 178, 106);
        ShowWindow(win, SW_SHOWNOACTIVATE);
        UpdateWindow(win);
    }
    ready.set_value(win);
    MSG msg;
    while (win && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
}

QJsonObject byId(const QJsonObject &result, int id) {
    for (const auto &v : result.value("elements").toArray())
        if (v.toObject().value("automation_id").toString() == QString::number(id)) return v.toObject();
    return {};
}

int test(HWND win) {
    VisionService service;
    WindowControls &ui = service.controls();
    std::atomic_bool cancel{false};
    QJsonObject result;
    QString code, msg;
    const QJsonObject request{{"handle", QString::number(quintptr(win))}, {"pid", qint64(GetCurrentProcessId())}};
    auto inspect = [&](QJsonObject args, QString session = "a") {
        result = {}; code.clear(); msg.clear();
        return ui.inspect(session, args, &cancel, &result, &code, &msg);
    };
    auto act = [&](QJsonObject args, QString session = "a") {
        result = {}; code.clear(); msg.clear();
        return ui.act(session, args, &cancel, &result, &code, &msg);
    };
#define CHECK(condition) do { if (!(condition)) { \
    fprintf(stderr, "FAIL %d %s: %s %s %s\n", __LINE__, #condition, qPrintable(code), qPrintable(msg), \
            QJsonDocument(result).toJson(QJsonDocument::Compact).constData()); return 1; } } while (false)
    auto args = request;
    args["pid"] = 0;
    CHECK(!inspect(args) && code == "INVALID_ARGUMENT");
    args["pid"] = qint64(GetCurrentProcessId()) + 1;
    CHECK(!inspect(args) && code == "WINDOW_UNAVAILABLE");
    args = request;
    args["limit"] = 1;
    args["query"] = "save";
    CHECK(inspect(args) && result["count"] == 1 && result["truncated"].toBool());
    args["since"] = result["snapshot_id"];
    args["limit"] = 2;
    CHECK(!inspect(args) && code == "STALE_ELEMENT");
    CHECK(inspect(request));
    auto first = result;
    CHECK(result["framework"] == "unknown" && result["uia_coordinate_space"] == "unknown" &&
          result["compatibility"] == "pixel" && result["pixel_fallback"].toBool());
    CHECK(byId(first, 101)["name"] == "Save" && byId(first, 102)["name"] == "Save");
    CHECK(result["hierarchy_complete"].toBool());
    CHECK(byId(first, 101)["parent"] == "#0");
    const QJsonArray expectedPath{"#0", byId(first, 101)["element"]};
    CHECK(byId(first, 101)["path"].toArray() == expectedPath);
    CHECK(byId(first, 101)["children"].toArray().isEmpty());
    const auto tree = result["tree"].toArray();
    CHECK(tree.size() == 1 && tree.first().toObject()["element"] == "#0");
    CHECK(tree.first().toObject()["children"].toArray().size() >= 4);
    QImage desktop(320, 220, QImage::Format_RGB32);
    desktop.fill(Qt::black);
    const QRect frame = windowFrame(quintptr(win));
    CHECK(ui.markDesktop(&desktop, frame, &cancel, &result, &code, &msg));
    CHECK(result["marks"].toBool() && result["uia_available"].toBool() &&
          result["marked_count"].toInt() >= 3);
    args = request;
    args["limit"] = 2;
    args["offset"] = 2;
    CHECK(inspect(args, "page") && result["count"] == 2 && result["offset"] == 2 &&
          result["total_count"].toInt() >= 5 && result["has_more"].toBool() &&
          result["next_offset"] == 4);
    args = request;
    args["role"] = "button";
    args["name"] = "Save";
    args["match"] = "exact";
    CHECK(inspect(args, "semantic") && result["count"] == 2);
    args = request;
    args["automation_id"] = "102";
    args["match"] = "exact";
    CHECK(inspect(args, "semantic") && result["count"] == 1 && byId(result, 102)["element"] == "#1");
    CHECK(byId(first, 104).isEmpty() && !QJsonDocument(first).toJson().contains("private-marker"));
    CHECK(!byId(first, 105)["actions"].toArray().contains("set_value"));
    CHECK(!byId(first, 106)["enabled"].toBool() && byId(first, 106)["actions"].toArray().isEmpty());
    QJsonObject action{{"snapshot_id", first["snapshot_id"]}, {"element", byId(first, 102)["element"]}, {"action", "invoke"}};
    CHECK(!act(action, "b") && code == "STALE_ELEMENT");
    QJsonObject invalid = action;
    invalid["value"] = "unexpected";
    CHECK(!act(invalid) && code == "INVALID_ARGUMENT");
    invalid = action;
    invalid["action"] = "set_value";
    CHECK(!act(invalid) && code == "INVALID_ARGUMENT");
    invalid["value"] = "abc";
    CHECK(!act(invalid) && code == "UNSUPPORTED_ACTION");
    invalid["element"] = "#101";
    CHECK(!act(invalid) && code == "INVALID_ARGUMENT");
    cancel = true;
    CHECK(!act(action) && code == "CANCELLED");
    cancel = false;
    CHECK(act(action) && result["delivered"].toBool() && !result["verified"].toBool());
    CHECK(!act(action) && code == "STALE_ELEMENT");
    for (int i = 0; i < 50 && clicks == 0; ++i) Sleep(10);
    CHECK(clicks == 1);
    SetWindowTextW(GetDlgItem(win, 102), L"Updated");
    args = request;
    args["since"] = first["snapshot_id"];
    CHECK(inspect(args));
    CHECK(result["diff"].toObject()["changed"].toArray().contains(byId(result, 102)["element"]));
    CHECK(byId(result, 103)["actions"].toArray().contains("set_value"));
    QJsonObject write{{"snapshot_id", result["snapshot_id"]}, {"element", byId(result, 103)["element"]},
                      {"action", "set_value"}, {"value", QStringLiteral("Yiuk 测试")}};
    CHECK(!act(action) && code == "STALE_ELEMENT");
    CHECK(act(write) && result["verified"].toBool() && !result.contains("value"));
    CHECK(inspect(request));
    write["snapshot_id"] = result["snapshot_id"];
    write["element"] = byId(result, 103)["element"];
    write["value"] = "";
    CHECK(act(write) && result["verified"].toBool());
    CHECK(inspect(request));
    action["snapshot_id"] = result["snapshot_id"];
    action["element"] = byId(result, 102)["element"];
    SetWindowTextW(GetDlgItem(win, 102), L"Changed again");
    CHECK(!act(action) && code == "STALE_ELEMENT");
    CHECK(inspect(request));
    action["snapshot_id"] = result["snapshot_id"];
    service.forgetSession("a");
    CHECK(!act(action) && code == "STALE_ELEMENT" && clicks == 1);
    CHECK(inspect(request));
    args = request;
    args["since"] = result["snapshot_id"];
    ShowWindow(GetDlgItem(win, 102), SW_HIDE);
    CHECK(inspect(args) && result["diff"].toObject()["removed"].toArray().size() == 1);
    args["since"] = result["snapshot_id"];
    ShowWindow(GetDlgItem(win, 102), SW_SHOWNOACTIVATE);
    CHECK(inspect(args) && result["diff"].toObject()["added"].toArray().size() == 1);
    CHECK(inspect(request));
    QJsonObject scroll{{"snapshot_id", result["snapshot_id"]}, {"direction", "down"}, {"ticks", 2}, {"x", 300}, {"y", 50}};
    auto sendWheel = [&](QString session = "a") {
        return ui.scroll(session, scroll, &cancel, &result, &code, &msg);
    };
    CHECK(!sendWheel() && code == "INVALID_ARGUMENT"); // No image for these coordinates.
    args = request;
    args["max_width"] = 320;
    CHECK(service.captureWindow("a", args, &cancel, &result, &code, &msg));
    const auto path = result["path"].toString();
    QImage png(path);
    CHECK(!png.isNull() && png.width() == 320 && png.height() == result["height"].toInt());
    CHECK(result["marked_count"].toInt() >= 3 && result["annotate"].toBool());
    CHECK(!result.contains("screenshot_id") && service.store().count("a") == 0);
    CHECK(!service.releaseScreenshotFile("other", path, &code, &msg) && QFileInfo::exists(path));
    CHECK(service.releaseScreenshotFile("a", path, &code, &msg) && !QFileInfo::exists(path));
    scroll["snapshot_id"] = result["snapshot_id"];
    CHECK(!sendWheel("other") && code == "STALE_ELEMENT");
    scroll["x"] = 320;
    CHECK(!sendWheel() && code == "INVALID_ARGUMENT" && wheelY == 0);
    scroll["x"] = 300;
    CHECK(sendWheel() && result["delivered"].toBool() && wheelY == -240);
    // scroll 不消费快照：同一 snapshot_id 可以再次滚动（见 catalog.Scroll 契约）。
    CHECK(sendWheel() && result["delivered"].toBool() && wheelY == -480);
    args["annotate"] = false;
    CHECK(service.captureWindow("a", args, &cancel, &result, &code, &msg));
    const auto rawPath = result["path"].toString();
    CHECK(result["marked_count"].toInt() == 0 && QImage(rawPath) != png);
    scroll["snapshot_id"] = result["snapshot_id"];
    scroll["direction"] = "right";
    CHECK(sendWheel() && wheelX == 240);
    args["annotate"] = true;
    CHECK(service.captureWindow("a", args, &cancel, &result, &code, &msg));
    action["snapshot_id"] = result["snapshot_id"];
    action["element"] = byId(result, 102)["element"];
    CHECK(act(action));
    for (int i = 0; i < 50 && clicks == 1; ++i) Sleep(10);
    CHECK(clicks == 2);
    auto manage = [&](QJsonObject options) {
        return ui.manage("a", options, &cancel, &result, &code, &msg);
    };
    CHECK(inspect(request));
    scroll["snapshot_id"] = result["snapshot_id"];
    auto move = request;
    move["action"] = "frame";
    CHECK(!manage(move) && code == "INVALID_ARGUMENT");
    move["x"] = 30; move["y"] = 30; move["width"] = 390; move["height"] = 250;
    CHECK(manage(move) && result["verified"].toBool());
    CHECK(!sendWheel() && code == "STALE_ELEMENT");
    auto state = request;
    state["action"] = "minimize";
    CHECK(manage(state) && result["verified"].toBool());
    // 最小化窗口仍可读取 UIA；只有请求窗口图时才报 WINDOW_MINIMIZED。
    CHECK(inspect(request));
    QImage minimizedImage;
    CHECK(!ui.capture("a", request, &cancel, &result, &minimizedImage, &code, &msg) && code == "WINDOW_MINIMIZED");
    state["action"] = "restore";
    CHECK(manage(state) && result["verified"].toBool());
    CHECK(inspect(request));
    const auto input = byId(result, 103)["element"].toString();
    const auto button = byId(result, 102)["element"].toString();
    QJsonObject fill{{"action", "set_value"}, {"value", "test"}, {"element", input}, {"wait_for", "Save"}};
    QJsonObject push{{"action", "invoke"}, {"element", button}, {"expect", "Changed again"}};
    QJsonObject plan{{"snapshot_id", result["snapshot_id"]}, {"steps", QJsonArray{push, push}}};
    auto run = [&]() {
        result = {};
        return ui.runSteps("a", plan, &cancel, &result, &code, &msg);
    };
    CHECK(!run() && code == "INVALID_ARGUMENT" && clicks == 2);
    plan["steps"] = QJsonArray{fill, push};
    plan["observe"] = true;
    CHECK(run() && result["completed"] == 2 && result["results"].toArray().size() == 2);
    const auto observation = result["observation"].toObject();
    CHECK(observation.contains("diff") && observation["snapshot_id"] != plan["snapshot_id"]);
    CHECK(!run() && code == "STALE_ELEMENT");
    for (int i = 0; i < 50 && clicks == 2; ++i) Sleep(10);
    CHECK(clicks == 3);
    CHECK(inspect(request));
    plan["snapshot_id"] = result["snapshot_id"];
    fill["expect"] = "Never appears";
    plan["steps"] = QJsonArray{fill, push};
    CHECK(!run() && code == "CONDITION_NOT_MET" && result["phase"] == "expect");
    CHECK(result["completed"] == 0 && result["failed_step"] == 1 && result["results"].toArray().size() == 1 && clicks == 3);
    service.forgetSession("a");
    CHECK(!QFileInfo::exists(rawPath));
    puts("Window controls OK");
    return 0;
}
} // namespace

int main(int argc, char **argv) {
    QGuiApplication app(argc, argv);
    std::promise<HWND> ready;
    auto handle = ready.get_future();
    std::thread gui(createFixture, std::move(ready));
    const HWND window = handle.get();
    // A separate MCP/Qt process can exercise this exact surface. Report observations only;
    // no outside HWNDs, credentials or desktop contents are read by this mode.
    int status = 1;
    if (window && app.arguments().contains("--fixture")) {
        std::printf("%llu\n", static_cast<unsigned long long>(quintptr(window)));
        std::fflush(stdout);
        char command[32];
        while (std::fgets(command, sizeof(command), stdin) && command[0] != 'q') {
            wchar_t contents[64]{};
            GetWindowTextW(GetDlgItem(window, 103), contents, 64);
            std::printf("%d %d %d %d\n", clicks.load(), wheelY.load(), wheelX.load(),
                        wcscmp(contents, L"Yiuk 测试") == 0 ? 1 : 0);
            std::fflush(stdout);
        }
        status = 0;
    } else if (window) {
        status = test(window);
    }
    if (window) PostMessageW(window, WM_CLOSE, 0, 0);
    gui.join();
    return status;
}
