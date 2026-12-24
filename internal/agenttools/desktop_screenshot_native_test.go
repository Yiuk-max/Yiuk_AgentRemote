package agenttools

import (
	"context"
	"encoding/json"
	"os"
	"path/filepath"
	"testing"
)

// nativeBackend 同时实现 Backend 与 NativeInvoker：
// 用来验证 take_screenshot 的原生优先、脚本回退与错误处理。
type nativeBackend struct {
	nativeCalls  int
	commands     int
	downloads    int
	releases     int
	releasedPath string
	releaseErr   error
	imagePath    string
	nativeImpl   func(sessionID, operation string, arguments json.RawMessage) (json.RawMessage, error)
}

func (b *nativeBackend) InvokeNative(_ context.Context, sessionID, operation string, arguments json.RawMessage,
	timeout int) (json.RawMessage, error) {
	b.nativeCalls++
	// 临时截图回收在每条原生抓屏路径之后都会发生：统一在这里拦截，
	// 各用例只需要关心自己的业务操作。
	if operation == nativeScreenshotReleaseOperation {
		var parsed struct {
			Path string `json:"path"`
		}
		_ = json.Unmarshal(arguments, &parsed)
		b.releasedPath = parsed.Path
		if b.releaseErr != nil {
			return nil, b.releaseErr
		}
		b.releases++
		return json.RawMessage(`{"released":true}`), nil
	}
	return b.nativeImpl(sessionID, operation, arguments)
}

func (b *nativeBackend) Invoke(_ context.Context, req Request) (any, error) {
	switch req.Name {
	case ExecuteCommand:
		b.commands++
		return map[string]any{"request_id": "r1", "status": "queued"}, nil
	case GetCommandResult:
		// 脚本路径：抓屏脚本回 JSON 几何，点击脚本回坐标。
		return map[string]any{"status": "succeeded", "chunks": []map[string]any{
			{"stream": "stdout", "data": `{"path":"C:\\temp\\shot.png","left":0,"top":0,"screen_width":2560,"screen_height":1600,"width":1568,"height":980,"x":0,"y":0}` + "\r\n"},
		}}, nil
	case DownloadFile:
		b.downloads++
		// 上一张截图读完就被删掉了；模拟设备每次都提供一个可读的新文件。
		if _, err := os.Stat(b.imagePath); err != nil {
			_ = os.WriteFile(b.imagePath, []byte("png-bytes"), 0o600)
		}
		return map[string]any{"local_path": b.imagePath}, nil
	}
	return nil, nil
}

func nativeBackendWithImage(t *testing.T) *nativeBackend {
	t.Helper()
	imagePath := filepath.Join(t.TempDir(), "shot.png")
	if err := os.WriteFile(imagePath, []byte("png-bytes"), 0o600); err != nil {
		t.Fatal(err)
	}
	// 截图后的 screen.release 在后台限流执行（共享槽位只有 4 个）。
	// 每个测试结束前等它收敛，避免上一个测试遗留的后台 release 占满槽位，
	// 让后续测试的异步 release 被直接丢弃而出现偶发失败。
	t.Cleanup(screenshotReleaseWait.Wait)
	return &nativeBackend{imagePath: imagePath}
}

func TestTakeScreenshotPrefersNativeChannel(t *testing.T) {
	backend := nativeBackendWithImage(t)
	backend.nativeImpl = func(sessionID, operation string, arguments json.RawMessage) (json.RawMessage, error) {
		if operation == nativeClickOperation {
			// 后续的 click 也会走原生通道：这里只回一个最小信封。
			return json.RawMessage(`{"x":100,"y":200,"screen_x":100,"screen_y":200,"foreground_title":"Notepad"}`), nil
		}

		if operation != nativeScreenshotOperation {
			t.Fatalf("got operation %q, want %q", operation, nativeScreenshotOperation)
		}
		var parsed struct {
			MaxWidth int    `json:"max_width"`
			Format   string `json:"format"`
			Save     bool   `json:"save"`
		}
		if err := json.Unmarshal(arguments, &parsed); err != nil {
			t.Fatalf("native arguments are not JSON: %v", err)
		}
		if parsed.MaxWidth != defaultScreenshotMaxWidth || parsed.Format != "png" || !parsed.Save {
			t.Fatalf("unexpected native arguments %#v", parsed)
		}
		return json.RawMessage(`{"screenshot_id":"0123456789ab","path":"C:\\temp\\shot.png","format":"png",` +
			`"width":1568,"height":980,"screen_left":-1920,"screen_top":0,"screen_width":3840,"screen_height":1600}`), nil
	}
	core := NewCore(backend)

	response := core.Call(context.Background(), TakeScreenshot, json.RawMessage(`{"session_id":"s1"}`))
	if !response.OK {
		t.Fatalf("native screenshot failed: %#v", response)
	}
	if len(response.Images) != 1 || string(response.Images[0].Data) != "png-bytes" {
		t.Fatalf("unexpected images %#v", response.Images)
	}
	// 原生路径不能再去跑 PowerShell。
	if backend.commands != 0 {
		t.Fatalf("native screenshot ran %d scripts, want 0", backend.commands)
	}
	if backend.downloads != 1 {
		t.Fatalf("expected exactly one download, got %d", backend.downloads)
	}

	data, ok := response.Data.(map[string]any)
	if !ok {
		t.Fatalf("unexpected data %#v", response.Data)
	}
	if data["screenshot_id"] != "0123456789ab" {
		t.Fatalf("device screenshot id was not preserved: %#v", data["screenshot_id"])
	}
	if data["capture_source"] != "native" {
		t.Fatalf("capture_source = %#v, want native", data["capture_source"])
	}
	// T-25：结果必须带统一坐标空间标注；scale = 1568/3840 = 0.4083。
	if data["scale"] != 0.4083 {
		t.Fatalf("scale = %#v, want 0.4083", data["scale"])
	}
	if data["coordinate_space"] != "screenshot" {
		t.Fatalf("coordinate_space = %#v, want screenshot", data["coordinate_space"])
	}
	if note, _ := data["coordinate_note"].(string); note == "" {
		t.Fatal("coordinate_note must be present")
	}
	if data["screen_left"] != -1920 || data["screen_width"] != 3840 {
		t.Fatalf("negative virtual-screen origin was lost: %#v", data)
	}
	// 图片取走后设备上的临时文件必须被回收，否则长期运行会一直堆在设备磁盘上。
	// 回收在后台执行：工具结果不等它，测试在断言前等后台收敛。
	screenshotReleaseWait.Wait()
	if backend.releases != 1 || backend.releasedPath != `C:\temp\shot.png` {
		t.Fatalf("temp screenshot was not released: releases=%d path=%q", backend.releases, backend.releasedPath)
	}

	// 同一个 id 必须立刻能用于坐标操作：原生抓屏登记进 Go 侧快照。
	clicked := core.Call(context.Background(), Click, json.RawMessage(
		`{"session_id":"s1","x":100,"y":200,"screenshot_id":"0123456789ab"}`))
	if !clicked.OK {
		t.Fatalf("click with the native screenshot id failed: %#v", clicked)
	}
	// 再抓一张（换 id）后，旧 id 必须过期。
	backend.nativeImpl = func(string, string, json.RawMessage) (json.RawMessage, error) {
		return json.RawMessage(`{"screenshot_id":"ffffffffffff","path":"C:\\temp\\shot.png","format":"png",` +
			`"width":1568,"height":980,"screen_left":0,"screen_top":0,"screen_width":2560,"screen_height":1600}`), nil
	}
	if second := core.Call(context.Background(), TakeScreenshot, json.RawMessage(`{"session_id":"s1"}`)); !second.OK {
		t.Fatalf("second native screenshot failed: %#v", second)
	}
	stale := core.Call(context.Background(), Click, json.RawMessage(
		`{"session_id":"s1","x":100,"y":200,"screenshot_id":"0123456789ab"}`))
	if stale.OK || stale.Code != "STALE_SCREENSHOT" {
		t.Fatalf("got %#v, want STALE_SCREENSHOT for the superseded id", stale)
	}
}

func TestScreenshotModelCapture(t *testing.T) {
	backend := nativeBackendWithImage(t)
	backend.nativeImpl = func(sessionID, operation string, arguments json.RawMessage) (json.RawMessage, error) {
		if operation != nativeScreenshotOperation {
			t.Fatalf("got operation %q, want %q", operation, nativeScreenshotOperation)
		}
		var parsed struct {
			Model    bool   `json:"model"`
			MaxWidth int    `json:"max_width"`
			Marks    bool   `json:"marks"`
			Format   string `json:"format"`
			Save     bool   `json:"save"`
			Region   []int  `json:"region"`
		}
		if err := json.Unmarshal(arguments, &parsed); err != nil {
			t.Fatalf("native arguments are not JSON: %v", err)
		}
		if !parsed.Model {
			return json.RawMessage(`{"screenshot_id":"111111111111","path":"C:\\temp\\base.png","format":"png",` +
				`"width":1568,"height":880,"screen_left":0,"screen_top":0,"screen_width":2560,"screen_height":1440}`), nil
		}
		if !parsed.Model || parsed.MaxWidth != modelScreenshotMaxWidth || !parsed.Marks ||
			parsed.Format != "png" || !parsed.Save || len(parsed.Region) != 4 {
			t.Fatalf("unexpected model capture arguments %#v", parsed)
		}
		return json.RawMessage(`{"screenshot_id":"0123456789ab","path":"C:\\temp\\model.png","format":"png",` +
			`"width":1280,"height":720,"screen_left":0,"screen_top":0,"screen_width":2560,"screen_height":1440,` +
			`"marks":true,"marked_count":3,"uia_available":true,"mark_source":"uia"}`), nil
	}
	core := NewCore(backend)
	if response := core.Call(context.Background(), TakeScreenshot,
		json.RawMessage(`{"session_id":"s1"}`)); !response.OK {
		t.Fatalf("base screenshot failed: %#v", response)
	}
	response := core.Call(context.Background(), Screenshot,
		json.RawMessage(`{"session_id":"s1","region":[0,0,1568,880],"marks":true}`))
	if !response.OK {
		t.Fatalf("model screenshot failed: %#v", response)
	}
	data, _ := response.Data.(map[string]any)
	if data["model_capture"] != true || data["max_long_edge"] != modelScreenshotMaxWidth ||
		data["marks"] != true || data["marked_count"] != 3 ||
		data["uia_available"] != true || data["mark_source"] != "uia" {
		t.Fatalf("model screenshot fields wrong: %#v", data)
	}
	if len(response.Images) != 1 || backend.commands != 0 || backend.downloads != 2 {
		t.Fatalf("model screenshot transport wrong: images=%d commands=%d downloads=%d",
			len(response.Images), backend.commands, backend.downloads)
	}
}

func TestScreenshotRequiresNativeChannel(t *testing.T) {
	backend := nativeBackendWithImage(t)
	backend.nativeImpl = func(string, string, json.RawMessage) (json.RawMessage, error) {
		return nil, &Error{Code: "UNSUPPORTED_CLIENT", Message: "old client"}
	}

	response := NewCore(backend).Call(context.Background(), Screenshot,
		json.RawMessage(`{"session_id":"s1"}`))
	if response.OK || response.Code != "UNSUPPORTED_CLIENT" {
		t.Fatalf("got %#v, want UNSUPPORTED_CLIENT", response)
	}
	if backend.commands != 0 {
		t.Fatal("screenshot must not fall back to scripts")
	}
}

func TestScreenshotSchema(t *testing.T) {
	for _, input := range []string{
		`{"session_id":"s"}`,
		`{"session_id":"s","region":[0,0,640,480],"marks":false}`,
	} {
		if err := validateInput(json.RawMessage(input), Screenshot); err != nil {
			t.Fatalf("accepted screenshot input rejected: %v: %s", err, input)
		}
	}
	for _, input := range []string{
		`{"session_id":"s","region":[0,0,640]}`,
		`{"session_id":"s","marks":"yes"}`,
	} {
		if err := validateInput(json.RawMessage(input), Screenshot); err == nil {
			t.Fatalf("rejected screenshot input accepted: %s", input)
		}
	}
}

func TestTakeScreenshotFallsBackWhenNativeUnsupported(t *testing.T) {
	backend := nativeBackendWithImage(t)
	backend.nativeImpl = func(string, string, json.RawMessage) (json.RawMessage, error) {
		return nil, &Error{Code: "UNSUPPORTED_CLIENT", Message: "device does not advertise screen.capture"}
	}
	core := NewCore(backend)

	response := core.Call(context.Background(), TakeScreenshot, json.RawMessage(`{"session_id":"s1"}`))
	if !response.OK {
		t.Fatalf("script fallback failed: %#v", response)
	}
	if backend.nativeCalls != 1 {
		t.Fatalf("expected one native attempt, got %d", backend.nativeCalls)
	}
	if backend.commands == 0 {
		t.Fatal("fallback did not run the screenshot script")
	}
	data, _ := response.Data.(map[string]any)
	if data["capture_source"] != "script" {
		t.Fatalf("capture_source = %#v, want script", data["capture_source"])
	}
	if id, _ := data["screenshot_id"].(string); !validScreenshotID(id) {
		t.Fatalf("script path id %q is not a 12-char hex id", id)
	}
}

func TestTakeScreenshotSucceedsWhenReleaseFails(t *testing.T) {
	// 回收失败只能影响磁盘占用：截图本身已经读进内存，工具必须成功。
	backend := nativeBackendWithImage(t)
	backend.releaseErr = &Error{Code: "NATIVE_OPERATION_FAILED", Message: "device busy"}
	backend.nativeImpl = func(string, string, json.RawMessage) (json.RawMessage, error) {
		return captureEnvelope(), nil
	}
	core := NewCore(backend)
	response := core.Call(context.Background(), TakeScreenshot, json.RawMessage(`{"session_id":"s1"}`))
	if !response.OK {
		t.Fatalf("release failure broke the screenshot: %#v", response)
	}
	if backend.releases != 0 {
		t.Fatalf("expected the release to fail, got %d successful releases", backend.releases)
	}
}

// binaryDownloadBackend 在原生后端之上实现 BinaryDownloader：
// 截屏字节直接返回内存，不再走 download_file 的本地临时文件。
type binaryDownloadBackend struct {
	*nativeBackend
	data  []byte
	calls int
}

func (b *binaryDownloadBackend) DownloadBytes(context.Context, string, string) ([]byte, error) {
	b.calls++
	return append([]byte(nil), b.data...), nil
}

func TestTakeScreenshotUsesBinaryDownloader(t *testing.T) {
	base := nativeBackendWithImage(t)
	base.nativeImpl = func(string, string, json.RawMessage) (json.RawMessage, error) {
		return captureEnvelope(), nil
	}
	backend := &binaryDownloadBackend{nativeBackend: base, data: []byte("png-in-memory")}
	core := NewCore(backend)

	response := core.Call(context.Background(), TakeScreenshot, json.RawMessage(`{"session_id":"s1"}`))
	if !response.OK {
		t.Fatalf("screenshot failed: %#v", response)
	}
	if backend.calls != 1 || backend.downloads != 0 {
		t.Fatalf("binary download not used: calls=%d downloads=%d", backend.calls, backend.downloads)
	}
	if len(response.Images) != 1 || string(response.Images[0].Data) != "png-in-memory" {
		t.Fatalf("unexpected images %#v", response.Images)
	}
	screenshotReleaseWait.Wait()
	if backend.releases != 1 {
		t.Fatalf("async release did not run: %d", backend.releases)
	}
}

func TestTakeScreenshotRejectsMalformedNativeResult(t *testing.T) {
	cases := map[string]string{
		"invalid id":       `{"screenshot_id":"not-hex","path":"C:\\t\\s.png","format":"png","width":10,"height":10,"screen_width":10,"screen_height":10}`,
		"missing path":     `{"screenshot_id":"0123456789ab","format":"png","width":10,"height":10,"screen_width":10,"screen_height":10}`,
		"missing geometry": `{"screenshot_id":"0123456789ab","path":"C:\\t\\s.png","format":"png","width":0,"height":0,"screen_width":0,"screen_height":0}`,
	}
	for name, payload := range cases {
		t.Run(name, func(t *testing.T) {
			backend := nativeBackendWithImage(t)
			backend.nativeImpl = func(string, string, json.RawMessage) (json.RawMessage, error) {
				return json.RawMessage(payload), nil
			}
			core := NewCore(backend)
			response := core.Call(context.Background(), TakeScreenshot, json.RawMessage(`{"session_id":"s1"}`))
			if response.OK || response.Code != "SCREENSHOT_FAILED" {
				t.Fatalf("got %#v, want SCREENSHOT_FAILED", response)
			}
			// 设备已经执行过抓屏：不能偷偷再跑一遍脚本。
			if backend.commands != 0 || backend.downloads != 0 {
				t.Fatalf("malformed native result triggered fallback (commands=%d downloads=%d)",
					backend.commands, backend.downloads)
			}
		})
	}
}

func TestValidScreenshotID(t *testing.T) {
	for _, id := range []string{"0123456789ab", "ffffffffffff", "000000000000"} {
		if !validScreenshotID(id) {
			t.Fatalf("%q should be a valid screenshot id", id)
		}
	}
	for _, id := range []string{"", "0123456789a", "0123456789abc", "0123456789AB", "zzzzzzzzzzzz", "0123456789ag"} {
		if validScreenshotID(id) {
			t.Fatalf("%q should be rejected", id)
		}
	}
}

func TestValidateCaptureRegion(t *testing.T) {
	geometry := screenGeometry{Width: 1568, Height: 980, ScreenWidth: 3840, ScreenHeight: 2400}
	cases := []struct {
		name      string
		maxWidth  int
		region    []int
		hasLatest bool
		code      string // 空表示合法
	}{
		{"no region", 0, nil, false, ""},
		{"valid region", 0, []int{10, 20, 100, 200}, true, ""},
		{"region with max_width", 1568, []int{10, 20, 100, 200}, true, "INVALID_ARGUMENT"},
		{"empty area", 0, []int{10, 20, 10, 40}, true, "INVALID_ARGUMENT"},
		{"negative origin", 0, []int{-1, 0, 10, 10}, true, "INVALID_ARGUMENT"},
		{"out of bounds", 0, []int{0, 0, 2000, 100}, true, "INVALID_ARGUMENT"},
		{"no snapshot", 0, []int{0, 0, 10, 10}, false, "SCREENSHOT_REQUIRED"},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			err := validateCaptureRegion(tc.maxWidth, tc.region, geometry, tc.hasLatest)
			if tc.code == "" {
				if err != nil {
					t.Fatalf("expected ok, got %v", err)
				}
				return
			}
			toolErr, ok := err.(*Error)
			if !ok || toolErr.Code != tc.code {
				t.Fatalf("got %v, want code %s", err, tc.code)
			}
		})
	}
}

func TestTakeScreenshotRegionValidatesAndForwards(t *testing.T) {
	// 没有快照时 region 必须 SCREENSHOT_REQUIRED，且不能去抓屏。
	noShot := nativeBackendWithImage(t)
	noShot.nativeImpl = func(string, string, json.RawMessage) (json.RawMessage, error) {
		t.Fatal("native capture must not run without a snapshot")
		return nil, nil
	}
	noCore := NewCore(noShot)
	if resp := noCore.Call(context.Background(), TakeScreenshot, json.RawMessage(
		`{"session_id":"s1","region":[0,0,100,100]}`)); resp.OK || resp.Code != "SCREENSHOT_REQUIRED" {
		t.Fatalf("got %#v, want SCREENSHOT_REQUIRED", resp)
	}

	// region 与 max_width 互斥；越界拒绝。
	conflict := NewCore(nativeBackendWithImage(t))
	conflict.desktop.remember("s1", screenshotRef{ID: "aaaaaaaaaaaa",
		Geometry: screenGeometry{Width: 1568, Height: 980, ScreenWidth: 3840, ScreenHeight: 2400}})
	if resp := conflict.Call(context.Background(), TakeScreenshot, json.RawMessage(
		`{"session_id":"s1","region":[0,0,100,100],"max_width":640}`)); resp.OK || resp.Code != "INVALID_ARGUMENT" {
		t.Fatalf("got %#v, want INVALID_ARGUMENT for region+max_width", resp)
	}
	if resp := conflict.Call(context.Background(), TakeScreenshot, json.RawMessage(
		`{"session_id":"s1","region":[0,0,2000,100]}`)); resp.OK || resp.Code != "INVALID_ARGUMENT" {
		t.Fatalf("got %#v, want INVALID_ARGUMENT for out-of-bounds region", resp)
	}

	// 合法 region：转发 region + scale，且不发 max_width。
	backend := nativeBackendWithImage(t)
	var forwarded map[string]any
	backend.nativeImpl = func(_ string, operation string, arguments json.RawMessage) (json.RawMessage, error) {
		if operation != nativeScreenshotOperation {
			t.Fatalf("unexpected native operation %q", operation)
		}
		_ = json.Unmarshal(arguments, &forwarded)
		return captureEnvelope(), nil
	}
	core := NewCore(backend)
	core.desktop.remember("s1", screenshotRef{ID: "aaaaaaaaaaaa",
		Geometry: screenGeometry{Width: 1568, Height: 980, ScreenWidth: 3840, ScreenHeight: 2400}})
	resp := core.Call(context.Background(), TakeScreenshot, json.RawMessage(
		`{"session_id":"s1","region":[100,100,500,400],"scale":2.0}`))
	if !resp.OK {
		t.Fatalf("region screenshot failed: %#v", resp)
	}
	if region, ok := forwarded["region"].([]any); !ok || len(region) != 4 {
		t.Fatalf("region was not forwarded: %#v", forwarded["region"])
	}
	if forwarded["scale"] != 2.0 {
		t.Fatalf("scale was not forwarded: %#v", forwarded["scale"])
	}
	if _, sent := forwarded["max_width"]; sent {
		t.Fatalf("max_width must not be sent with region: %#v", forwarded)
	}
}
