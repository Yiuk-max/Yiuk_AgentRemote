# Vision spike

视觉定位与性能测量用的独立工程，不是产品构建的一部分。产品实现位于 `qt-client/src/vision/`。

主要内容：

- `src/fixtures.cpp`：生成多 DPI、明暗主题的测试画面与模板。
- `src/opencv_matcher.cpp`：OpenCV `TM_CCOEFF_NORMED` 匹配。
- `src/ncc_matcher.cpp` / `src/selftest_ncc.cpp`：手写 NCC 基线与自检。
- `src/probe_uia.cpp`、`src/probe_screen.cpp`、`src/probe_winrt_ocr.cpp`：UIA、GDI 抓屏和 Windows OCR 探针。
- `src/bench_vision.cpp`：基准入口。

结论：正式实现使用 OpenCV（`core` + `imgproc` 静态库）；MinGW GCC 13.1 编译 WinRT/UIA 代码需要 `-fno-devirtualize`。`out/` 和 `third_party/` 是本地生成物，不入库。
