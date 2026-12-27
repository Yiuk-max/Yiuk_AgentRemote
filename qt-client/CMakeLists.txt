cmake_minimum_required(VERSION 3.21)
project(YiukDeviceAssist VERSION 0.2.10 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTOUIC ON)
set(CMAKE_AUTORCC ON)

find_package(Qt6 6.4 REQUIRED COMPONENTS Widgets Network WebSockets)

# 视觉/抓屏公共库。设备端、互操作程序与测试程序共用同一份实现，
# 避免 screenshot_id、坐标基准与临时截图生命周期出现两套互相矛盾的逻辑。
add_library(yiuk-vision STATIC
    src/vision/screengrab.cpp
    src/vision/screengrab.h
    src/vision/snapshotstore.cpp
    src/vision/snapshotstore.h
    src/vision/sessionlimiter.cpp
    src/vision/sessionlimiter.h
    src/vision/devicegate.cpp
    src/vision/devicegate.h
    src/vision/textlocator.cpp
    src/vision/textlocator.h
    src/vision/uiacom.h
    src/vision/windowcontrols.cpp
    src/vision/windowcontrols.h
    src/vision/framework.cpp
    src/vision/framework.h
    src/vision/windowimage.h
    src/vision/windowimage.cpp
    src/vision/templatematcher.cpp
    src/vision/templatematcher.h
    src/vision/apppaths.cpp
    src/vision/apppaths.h
    src/vision/visionservice.cpp
    src/vision/visionservice.h
    src/vision/screenshotpush.cpp
    src/vision/screenshotpush.h
    src/vision/requestparser.cpp
    src/vision/requestparser.h
    src/vision/failure.h
    src/vision/ocrlocator.cpp
    src/vision/ocrlocator.h
    src/vision/roicache.cpp
    src/vision/roicache.h
)
target_include_directories(yiuk-vision PUBLIC src)
# 点击（含变化检测）需要输入内核：vision 依赖 input，反向不依赖。
target_link_libraries(yiuk-vision PUBLIC Qt6::Gui yiuk-input)
if(WIN32)
    # 抓屏走 GDI，文本定位走 UIA（COM），OCR 走 WinRT（windowsapp / combase）：
    # MinGW 下这些系统库必须显式链接，否则 WindowsCreateString / RoInitialize 会未定义。
    target_link_libraries(yiuk-vision PUBLIC gdi32 user32 ole32 oleaut32 uuid windowsapp psapi)
    # NOMINMAX 防止 windows.h 的 min/max 宏破坏 std::max；UIA 需要 _WIN32_WINNT >= Win7。
    target_compile_definitions(yiuk-vision PRIVATE
        UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00)
endif()
set_target_properties(yiuk-vision PROPERTIES FOLDER "libs")

# 浏览器 CDP 客户端：只在设备端本地运行，使用受控的 Chrome/Edge
# 远程调试端口；不把 Node 或第三方驱动塞进默认发布包。
add_library(yiuk-browser STATIC
    src/browser/browserclient.cpp
    src/browser/browserclient.h
)
target_include_directories(yiuk-browser PUBLIC src)
target_link_libraries(yiuk-browser PUBLIC Qt6::Core Qt6::Network Qt6::WebSockets yiuk-vision)
set_target_properties(yiuk-browser PROPERTIES FOLDER "libs")

# OpenCV：P0 已经在 spike/vision 里用同一套 MinGW 静态构建（core + imgproc）。
# 找不到就关闭图像模板匹配（编译期 YIUK_HAS_OPENCV 区分，运行时返回 UNSUPPORTED_OPERATION），
# 不让"没有 OpenCV"变成构建失败。
# Windows.Media.Ocr 的 ABI 手写接口在 -O2/-O3 下会被 MinGW 反优化成 __cxa_pure_virtual
# （运行时 0xC0000005），见 docs/README.md 与 spike/vision/src/probe_winrt_ocr.cpp。
set_source_files_properties(src/vision/ocrlocator.cpp PROPERTIES COMPILE_OPTIONS "-fno-devirtualize")
# 同上：textlocator 也直接调 UIA COM 接口（InvokePattern），同样禁用虚调用反优化。
set_source_files_properties(src/vision/textlocator.cpp src/vision/windowcontrols.cpp PROPERTIES COMPILE_OPTIONS "-fno-devirtualize")

option(YIUK_REQUIRE_OPENCV "Fail configuration if image template matching is unavailable" OFF)
set(YIUK_OPENCV_STATIC "${CMAKE_CURRENT_SOURCE_DIR}/../spike/vision/third_party/install-opencv/x64/mingw/staticlib")
if(EXISTS "${YIUK_OPENCV_STATIC}/OpenCVConfig.cmake")
    set(OpenCV_DIR "${YIUK_OPENCV_STATIC}")
    find_package(OpenCV QUIET COMPONENTS core imgproc)
endif()
if(OpenCV_FOUND)
    message(STATUS "yiuk-vision: OpenCV ${OpenCV_VERSION} from ${OpenCV_DIR}")
    target_include_directories(yiuk-vision PUBLIC ${OpenCV_INCLUDE_DIRS})
    target_link_libraries(yiuk-vision PUBLIC ${OpenCV_LIBS})
    target_compile_definitions(yiuk-vision PUBLIC YIUK_HAS_OPENCV=1)
elseif(YIUK_REQUIRE_OPENCV)
    message(FATAL_ERROR "OpenCV core/imgproc is required for this build")
else()
    message(STATUS "yiuk-vision: OpenCV not found, image template matching disabled")
endif()

# 原生鼠标输入：SendInput 绝对坐标、确定性 ease-in-out 轨迹、按键安全释放、
# 点击前后的局部变化采样。与 vision 分开成两个库：视觉可以单独测试，
# 输入可以单独测试，谁都不需要拉起整个客户端。
add_library(yiuk-input STATIC
    src/input/inputcontroller.cpp
    src/input/inputcontroller.h
)
target_include_directories(yiuk-input PUBLIC src)
target_link_libraries(yiuk-input PUBLIC Qt6::Core Qt6::Gui)
if(WIN32)
    # sampleRegion 用 DwmFlush 等合成，避免点击后采样到上一帧。
    target_link_libraries(yiuk-input PUBLIC user32 dwmapi)
endif()
set_target_properties(yiuk-input PROPERTIES FOLDER "libs")

qt_add_executable(yiuk-device-assist WIN32
    src/main.cpp
    src/apphelpers.cpp
    src/apphelpers.h
    src/glyph.cpp
    src/glyph.h
    src/titlebar.cpp
    src/titlebar.h
    src/yiukdialog.cpp
    src/yiukdialog.h
    src/userquestion.cpp
    src/userquestion.h
    src/questions.cpp
    src/mainwindow.cpp
    src/mainwindow.h
    src/pages_home.cpp
    src/pages_devices.cpp
    src/pages_settings.cpp
    src/platformlink.cpp
    src/platformevents.cpp
    src/platformevents_vision.cpp
    src/screenshotpush.cpp
    src/sessionflow.cpp
    src/activity.cpp
    src/activitypanel.cpp
    src/activitypanel.h
    src/localtools.cpp
    src/powershellrunner.cpp
    src/powershellrunner.h
    src/nativeops.cpp
    src/nativeops.h
    src/windowenum.cpp
    src/windowenum.h
    src/localbridge.cpp
    src/localbridge.h
    src/platformclient.cpp
    src/platformclient.h
    src/securestore.cpp
    src/securestore.h
    resources/qt-client.qrc
)

if(WIN32)
    enable_language(RC)
    # One generated resource carries the icon plus the file version, so
    # Explorer/setup.exe and the window title can never disagree on the version.
    string(REPLACE "." "," YIUK_RC_FILEVERSION "${PROJECT_VERSION},0")
    # The generated resource carries icons + version info; regenerate it when
    # the artwork changes (windres emits no depfile for ICON statements).
    function(yiuk_add_version_resource target internal filename description)
        set(YIUK_RC_INTERNAL "${internal}")
        set(YIUK_RC_FILENAME "${filename}")
        set(YIUK_RC_DESCRIPTION "${description}")
        set(rc_file "${CMAKE_CURRENT_BINARY_DIR}/${internal}.rc")
        configure_file(resources/app-version.rc.in "${rc_file}" @ONLY)
        set_property(SOURCE "${rc_file}" PROPERTY OBJECT_DEPENDS
            "${CMAKE_CURRENT_SOURCE_DIR}/resources/app.ico;${CMAKE_CURRENT_SOURCE_DIR}/resources/tray.ico;${CMAKE_CURRENT_SOURCE_DIR}/resources/resource.h")
        target_sources(${target} PRIVATE "${rc_file}")
        set(${target}_RC_FILE "${rc_file}" PARENT_SCOPE)
    endfunction()
    yiuk_add_version_resource(yiuk-device-assist "yiuk-device-assist" "yiuk-device-assist.exe" "Yiuk Device Assist")
    target_include_directories(yiuk-device-assist PRIVATE resources)
    target_link_libraries(yiuk-device-assist PRIVATE crypt32)
endif()

# 只读活动日志运行在独立的 Qt-free 进程中：这是原生逐像素透明的 Win32 窗口
# 所有者可随时关闭或重新打开而不影响会话；客户端通过 stdin 向其传输协议行
add_executable(yiuk-activity-panel WIN32
    src/panel/main.cpp
    src/panel/panelpipe.cpp
    src/panel/panelpipe.h
    src/panel/paneltext.cpp
    src/panel/paneltext.h
    src/panel/paneltypes.h
    src/panel/panelwindow.cpp
    src/panel/panelwindow.h
)
target_include_directories(yiuk-activity-panel PRIVATE resources)
if(WIN32)
    yiuk_add_version_resource(yiuk-activity-panel "yiuk-activity-panel" "yiuk-activity-panel.exe" "Yiuk Activity Panel")
endif()
target_compile_definitions(yiuk-activity-panel PRIVATE
    UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00)
target_link_libraries(yiuk-activity-panel PRIVATE gdiplus shell32 user32 gdi32)
if(MINGW)
    # 面板只依赖系统 DLL，因此不链接 MinGW 运行时 DLL
    target_link_options(yiuk-activity-panel PRIVATE -static-libgcc -static-libstdc++)
endif()
add_dependencies(yiuk-device-assist yiuk-activity-panel)

target_link_libraries(yiuk-device-assist PRIVATE Qt6::Widgets Qt6::Network Qt6::WebSockets yiuk-vision yiuk-browser yiuk-input)

# 将 CMake 项目版本提供给界面，确保支持报告始终注明当前运行的客户端版本
target_compile_definitions(yiuk-device-assist PRIVATE YIUK_CLIENT_VERSION="${PROJECT_VERSION}")

# 将 Agent MCP 适配器及本机模式完整后端与 Qt 客户端一起打包，用户无需安装 Go 或另行下载代码仓库
find_program(YIUK_GO_EXECUTABLE go)
if(YIUK_GO_EXECUTABLE)
    file(GLOB_RECURSE YIUK_GO_SOURCES CONFIGURE_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/../cmd/**/*.go"
        "${CMAKE_CURRENT_SOURCE_DIR}/../internal/**/*.go"
        "${CMAKE_CURRENT_SOURCE_DIR}/../go.mod"
        "${CMAKE_CURRENT_SOURCE_DIR}/../go.sum"
    )
    function(yiuk_add_go_binary target_name pkg_path exe_name)
        set(out_path "${CMAKE_CURRENT_BINARY_DIR}/${exe_name}")
        add_custom_command(
            OUTPUT "${out_path}"
            COMMAND "${YIUK_GO_EXECUTABLE}" build -o "${out_path}" "${pkg_path}"
            WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/.."
            DEPENDS ${YIUK_GO_SOURCES}
            COMMENT "Building bundled ${exe_name}"
            VERBATIM
        )
        add_custom_target(${target_name} ALL DEPENDS "${out_path}")
        add_dependencies(yiuk-device-assist ${target_name})
        set_target_properties(${target_name} PROPERTIES FOLDER "bundled")
    endfunction()

    yiuk_add_go_binary(yiuk-mcp "./cmd/yiuk-mcp" "yiuk-mcp.exe")
    yiuk_add_go_binary(yiuk-dev-redis "./cmd/dev-redis" "dev-redis.exe")
    yiuk_add_go_binary(yiuk-platform-core "./cmd/platform-core" "platform-core.exe")
    yiuk_add_go_binary(yiuk-platform-gateway "./cmd/platform-gateway" "platform-gateway.exe")

    configure_file("${CMAKE_CURRENT_SOURCE_DIR}/../configs/platform.local.yaml"
        "${CMAKE_CURRENT_BINARY_DIR}/configs/platform.local.yaml" COPYONLY)
    configure_file("${CMAKE_CURRENT_SOURCE_DIR}/resources/AGENT_GUIDE.md"
        "${CMAKE_CURRENT_BINARY_DIR}/AGENT_GUIDE.md" COPYONLY)
else()
    message(WARNING "Go was not found; yiuk-mcp.exe and local backend binaries will not be bundled")
endif()

# 可选的无界面互操作测试程序，用于验证与 Go 平台服务端之间的协议
# 使用 -DYIUK_BUILD_TESTS=ON 构建
option(YIUK_BUILD_TESTS "Build the Qt platform interop harness" OFF)
if(YIUK_BUILD_TESTS)
    # Reuse the shipped UI sources so integration tests exercise real styling,
    # authorization and session cleanup, not a parallel mock dialog.
    get_target_property(YIUK_UI_SOURCES yiuk-device-assist SOURCES)
    list(REMOVE_ITEM YIUK_UI_SOURCES src/main.cpp "${yiuk-device-assist_RC_FILE}")
    qt_add_executable(yiuk-question-interop tests/userquestion_interop.cpp ${YIUK_UI_SOURCES})
    set_target_properties(yiuk-question-interop PROPERTIES WIN32_EXECUTABLE FALSE)
    target_include_directories(yiuk-question-interop PRIVATE src)
    target_link_libraries(yiuk-question-interop PRIVATE Qt6::Widgets Qt6::Network yiuk-vision yiuk-browser yiuk-input crypt32)
    target_compile_definitions(yiuk-question-interop PRIVATE YIUK_CLIENT_VERSION="${PROJECT_VERSION}")
    add_dependencies(yiuk-question-interop yiuk-activity-panel)

    # 原生操作分发器的行为测试：不需要平台，也不需要 GUI 交互
    qt_add_executable(yiuk-nativeops-test
        tests/nativeops_test.cpp
        src/nativeops.cpp
        src/nativeops.h
    )
    set_target_properties(yiuk-nativeops-test PROPERTIES WIN32_EXECUTABLE FALSE)
    target_include_directories(yiuk-nativeops-test PRIVATE src)
    target_link_libraries(yiuk-nativeops-test PRIVATE Qt6::Core yiuk-vision)

    # 视觉模块的行为测试：快照、会话节流、缩放与图片落盘（不需要平台，不需要 GUI 交互）。
    qt_add_executable(yiuk-vision-test tests/vision_test.cpp)
    set_target_properties(yiuk-vision-test PROPERTIES WIN32_EXECUTABLE FALSE)
    target_link_libraries(yiuk-vision-test PRIVATE yiuk-vision)

    # 截图推流纯逻辑测试：调度器、几何表、缩略图差分（不需要平台/真机桌面）。
    qt_add_executable(yiuk-screenshotpush-test tests/screenshotpush_test.cpp)
    set_target_properties(yiuk-screenshotpush-test PROPERTIES WIN32_EXECUTABLE FALSE)
    target_link_libraries(yiuk-screenshotpush-test PRIVATE yiuk-vision)

    # UIA fixture: no synthetic keyboard or mouse input, requires an unlocked Windows desktop.
    add_executable(yiuk-windowcontrols-test tests/windowcontrols_test.cpp)
    target_link_libraries(yiuk-windowcontrols-test PRIVATE yiuk-vision)

    # 真机验收目标窗口：左半区等点击、右半区等悬停；由互操作程序真实投递输入。
    add_executable(yiuk-input-fixture tests/input_fixture.cpp)
    set_target_properties(yiuk-input-fixture PROPERTIES WIN32_EXECUTABLE FALSE)
    if(WIN32)
        target_link_libraries(yiuk-input-fixture PRIVATE user32 gdi32)
    endif()

    # 本机 MCP 桥：token、两个通道、请求体上限与原生操作的异步回包（不碰屏幕）。
    qt_add_executable(yiuk-localbridge-test tests/localbridge_test.cpp src/localbridge.cpp src/localbridge.h)
    set_target_properties(yiuk-localbridge-test PROPERTIES WIN32_EXECUTABLE FALSE)
    target_include_directories(yiuk-localbridge-test PRIVATE src)
    target_link_libraries(yiuk-localbridge-test PRIVATE Qt6::Network)

    qt_add_executable(yiuk-browser-test tests/browser_test.cpp)
    set_target_properties(yiuk-browser-test PROPERTIES WIN32_EXECUTABLE FALSE)
    target_link_libraries(yiuk-browser-test PRIVATE yiuk-browser)

    qt_add_executable(yiuk-framework-test tests/framework_test.cpp)
    set_target_properties(yiuk-framework-test PROPERTIES WIN32_EXECUTABLE FALSE)
    target_link_libraries(yiuk-framework-test PRIVATE yiuk-vision)

    # CTest：把不依赖"看着桌面"的测试接进来（CI 上 ctest 要能跑）。
    # click-target 会真的动鼠标：拿不到前台窗口时它返回 2，CTest 按 SKIP 计（红色只在真失败时）。
    enable_testing()
    foreach(YIUK_CTEST_TARGET yiuk-vision-test yiuk-screenshotpush-test yiuk-input-test yiuk-nativeops-test yiuk-localbridge-test yiuk-browser-test yiuk-framework-test yiuk-platform-link-test)
        add_test(NAME ${YIUK_CTEST_TARGET} COMMAND ${YIUK_CTEST_TARGET})
    endforeach()
    add_test(NAME yiuk-windowcontrols-test COMMAND yiuk-windowcontrols-test)
    set_tests_properties(yiuk-windowcontrols-test PROPERTIES TIMEOUT 30 LABELS desktop)
    add_test(NAME yiuk-click-target-test COMMAND yiuk-click-target-test)
    set_tests_properties(yiuk-click-target-test PROPERTIES SKIP_RETURN_CODE 2)

    # click_target 真机验收：真窗口 + 真 UIA + 真 SendInput，判据是窗口收到的点击事件。
    # 会真的动鼠标，所以只在 YIUK_BUILD_TESTS 里构建、且由人手动跑。
    qt_add_executable(yiuk-click-target-test tests/click_target_test.cpp)
    set_target_properties(yiuk-click-target-test PROPERTIES WIN32_EXECUTABLE FALSE)
    target_include_directories(yiuk-click-target-test PRIVATE src)
    target_link_libraries(yiuk-click-target-test PRIVATE Qt6::Widgets yiuk-vision)

    # 原生输入的行为测试：轨迹端点/单调性/可复现性、灰度变化判据、点击区域采样。
    # 不注入键鼠：只验证纯逻辑与"采样能拿到数据"，真实点击由真机验收。
    qt_add_executable(yiuk-input-test tests/input_test.cpp)
    set_target_properties(yiuk-input-test PROPERTIES WIN32_EXECUTABLE FALSE)
    target_link_libraries(yiuk-input-test PRIVATE yiuk-input)

    qt_add_executable(yiuk-platform-interop
        tests/platform_interop.cpp
        src/platformclient.cpp
        src/platformclient.h
        src/securestore.cpp
        src/securestore.h
        src/nativeops.cpp
        src/nativeops.h
    )
    target_include_directories(yiuk-platform-interop PRIVATE src)
    # 该测试程序是无界面的诊断工具：保留控制台子系统，使 CI 和终端能显示 qInfo/qWarning 输出
    set_target_properties(yiuk-platform-interop PROPERTIES WIN32_EXECUTABLE FALSE)
    target_link_libraries(yiuk-platform-interop PRIVATE Qt6::Core Qt6::Network yiuk-vision yiuk-input)
    if(WIN32)
        target_link_libraries(yiuk-platform-interop PRIVATE crypt32)
    endif()

    # 平台链路存活 / 重连状态机的离线测试：进程内 QTcpServer 假平台 + 手写 WebSocket 握手与帧。
    # 覆盖 "平台静默要能发现极线"、"建连失败要持续重试"、"断开必须可观测且不再自动重连"。
    qt_add_executable(yiuk-platform-link-test
        tests/platform_link_test.cpp
        src/platformclient.cpp
        src/platformclient.h
    )
    set_target_properties(yiuk-platform-link-test PROPERTIES WIN32_EXECUTABLE FALSE)
    target_include_directories(yiuk-platform-link-test PRIVATE src)
    target_link_libraries(yiuk-platform-link-test PRIVATE Qt6::Core Qt6::Network)
endif()

if(MINGW)
    target_link_options(yiuk-device-assist PRIVATE -mwindows)
endif()
