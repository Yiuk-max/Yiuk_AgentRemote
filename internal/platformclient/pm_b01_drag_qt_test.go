package platformclient_test

import (
	"bufio"
	"bytes"
	"context"
	"encoding/json"
	"os"
	"os/exec"
	"path/filepath"
	"runtime"
	"strings"
	"testing"
	"time"

	"agentremote/internal/agenttools"
	"agentremote/internal/localbridge"
)

// 真机拖动验收：真实 Qt MainWindow 注册的 input.drag → NativeOperationDispatcher →
// SendInput，及 Go agenttools.Core(localbridge) 端到端。
//
// 默认跳过（会抢焦点并真实注入鼠标）。开启方式：
//
//	YIUK_DRAG_QT_EXE=<yiuk-question-interop.exe>
//
// 拖动落点只在本 fixture 自己的两个窗口上（"Yiuk Drag Test" / "Secondary"），
// 控制命令只切换自有窗口，绝不向无关应用发送输入。
//
// 辅助函数都绑定子测试的 *testing.T（或显式传入），避免某个分支 Fatal 打断整个矩阵。
func TestDragAgainstRealClient(t *testing.T) {
	if runtime.GOOS != "windows" {
		t.Skip("drag requires Windows")
	}
	executable := os.Getenv("YIUK_DRAG_QT_EXE")
	if executable == "" {
		t.Skip("set YIUK_DRAG_QT_EXE to the built yiuk-question-interop executable")
	}
	root := t.TempDir()
	control := filepath.Join(root, "control.txt")
	ctx, cancel := context.WithTimeout(context.Background(), 120*time.Second)
	defer cancel()
	cmd := exec.CommandContext(ctx, executable, "--drag")
	cmd.Env = append(os.Environ(),
		"LOCALAPPDATA="+root, "APPDATA="+root,
		"QT_QPA_PLATFORM=windows", "YIUK_QUESTION_CONTROL="+control,
		"YIUK_QUESTION_LOCAL=0", "YIUK_PLATFORM_ADDRESS=")
	var stderr bytes.Buffer
	cmd.Stderr = &stderr
	stdout, err := cmd.StdoutPipe()
	if err != nil {
		t.Fatal(err)
	}
	if err := cmd.Start(); err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() {
		// 收尾：先恢复光标，再退出；最后强杀保证自有进程不残留。
		_ = os.WriteFile(control, []byte("restore-cursor"), 0o600)
		time.Sleep(150 * time.Millisecond)
		_ = os.WriteFile(control, []byte("quit"), 0o600)
		time.Sleep(150 * time.Millisecond)
		_ = cmd.Process.Kill()
		_ = cmd.Wait()
		if t.Failed() {
			t.Logf("fixture stderr:\n%s", stderr.String())
		}
	})

	events := make(chan event, 512)
	go func() {
		defer close(events)
		scanner := bufio.NewScanner(stdout)
		for scanner.Scan() {
			var parsed event
			if json.Unmarshal(scanner.Bytes(), &parsed) == nil {
				events <- parsed
			}
		}
	}()

	sendCommand := func(t *testing.T, action string) {
		t.Helper()
		if err := os.WriteFile(control, []byte(action), 0o600); err != nil {
			t.Fatal(err)
		}
	}
	waitEvent := func(t *testing.T, timeout time.Duration, match func(event) bool) event {
		t.Helper()
		deadline := time.Now().Add(timeout)
		for time.Now().Before(deadline) {
			select {
			case e, ok := <-events:
				if !ok {
					t.Fatalf("fixture exited early: %s", stderr.String())
				}
				if match(e) {
					return e
				}
			case <-time.After(100 * time.Millisecond):
			}
		}
		t.Fatalf("timed out waiting for fixture event; stderr:\n%s", stderr.String())
		return nil
	}
	readStats := func(t *testing.T) event {
		t.Helper()
		sendCommand(t, "status")
		return waitEvent(t, 5*time.Second, func(e event) bool { return e["status"] == true })
	}
	ensureForeground := func(t *testing.T) {
		t.Helper()
		sendCommand(t, "activate-primary")
		waitEvent(t, 5*time.Second, func(e event) bool { return e["activated"] == "primary" })
		for deadline := time.Now().Add(6 * time.Second); time.Now().Before(deadline); {
			st := readStats(t)
			if title, _ := st["foreground_title"].(string); strings.Contains(title, "Yiuk Drag Test") {
				return
			}
			time.Sleep(200 * time.Millisecond)
		}
		t.Fatalf("primary window is not foreground; refusing to inject input")
	}

	// 等待 ready：拿到拖动区域（逻辑坐标）与 DPI。
	var ready event
	for ready == nil {
		e := waitEvent(t, 20*time.Second, func(e event) bool { return e["ready"] == true })
		ready = e
	}
	dpr := number(t, ready["dpr"])
	if dpr <= 0 {
		dpr = 1
	}
	areaX := number(t, ready["area_x"]) * dpr
	areaY := number(t, ready["area_y"]) * dpr
	areaW := number(t, ready["area_w"]) * dpr
	areaH := number(t, ready["area_h"]) * dpr
	t.Logf("drag area (physical): x=%v y=%v w=%v h=%v dpr=%v", areaX, areaY, areaW, areaH, dpr)
	ensureForeground(t)

	// 本地桥接配置：当前 portable 构建把 local-api.json 写在 exe 旁的 data/ 目录。
	path := filepath.Join(filepath.Dir(executable), "data", "local-api.json")
	var cfg localbridge.Config
	for deadline := time.Now().Add(10 * time.Second); time.Now().Before(deadline); {
		data, err := os.ReadFile(path)
		if err == nil && json.Unmarshal(data, &cfg) == nil && cfg.Token != "" {
			break
		}
		time.Sleep(50 * time.Millisecond)
	}
	if cfg.Token == "" {
		t.Fatal("local bridge did not start")
	}
	core := agenttools.NewCore(localbridge.New(cfg))
	call := func(t *testing.T, name string, args any) map[string]any {
		t.Helper()
		raw, _ := json.Marshal(args)
		response := core.Call(ctx, name, raw)
		if !response.OK {
			t.Fatalf("%s failed: %+v", name, response)
		}
		data, _ := response.Data.(map[string]any)
		return data
	}
	rawCall := func(t *testing.T, name string, args map[string]any) (map[string]any, agenttools.Response) {
		t.Helper()
		raw, _ := json.Marshal(args)
		response := core.Call(ctx, name, raw)
		data, _ := response.Data.(map[string]any)
		return data, response
	}

	session := call(t, agenttools.RequestConnection, map[string]any{"device_id": "123456789", "purpose": "drag acceptance"})
	sessionID, _ := session["session_id"].(string)
	if sessionID == "" {
		t.Fatalf("no session id: %#v", session)
	}
	for deadline := time.Now().Add(10 * time.Second); time.Now().Before(deadline); {
		if call(t, agenttools.GetSessionStatus, map[string]any{"session_id": sessionID})["status"] == "active" {
			break
		}
		time.Sleep(100 * time.Millisecond)
	}

	shot := call(t, agenttools.TakeScreenshot, map[string]any{"session_id": sessionID})
	screenLeft := number(t, shot["screen_left"])
	screenTop := number(t, shot["screen_top"])
	screenW := number(t, shot["screen_width"])
	screenH := number(t, shot["screen_height"])
	shotW := number(t, shot["width"])
	shotH := number(t, shot["height"])
	toShot := func(physX, physY float64) (int, int) {
		return int((physX - screenLeft) * shotW / screenW), int((physY - screenTop) * shotH / screenH)
	}
	fromX, fromY := toShot(areaX+areaW/2, areaY+areaH/2)
	toX, toY := toShot(areaX+areaW/2+80*dpr, areaY+areaH/2+40*dpr)
	t.Logf("drag screenshot coords: from=(%d,%d) to=(%d,%d) screenshot_id=%v", fromX, fromY, toX, toY, shot["screenshot_id"])

	resetAndForeground := func(t *testing.T) {
		t.Helper()
		sendCommand(t, "reset")
		waitEvent(t, 5*time.Second, func(e event) bool { return e["reset"] == true })
		ensureForeground(t)
	}

	t.Run("mismatch_zero_input", func(t *testing.T) {
		resetAndForeground(t)
		before := readStats(t)
		bx, by := int(number(t, before["cursor_x"])), int(number(t, before["cursor_y"]))

		_, resp := rawCall(t, agenttools.Drag, map[string]any{
			"session_id": sessionID, "from": []int{fromX, fromY}, "to": []int{toX, toY},
			"screenshot_id": shot["screenshot_id"], "duration_ms": 200, "hold_ms": 50,
			"expect_window_title": "DefinitelyNotThisWindowTitle",
		})
		if resp.OK || resp.Code != "FOREGROUND_MISMATCH" {
			t.Fatalf("got %+v, want FOREGROUND_MISMATCH", resp)
		}
		respData, _ := resp.Data.(map[string]any)
		if sent, ok := respData["sent"].(bool); !ok || sent != false {
			t.Fatalf("mismatch must report sent=false: %+v", resp.Data)
		}
		after := readStats(t)
		if int(number(t, after["down"])) != 0 || int(number(t, after["move"])) != 0 || int(number(t, after["up"])) != 0 {
			t.Fatalf("mismatch delivered mouse events: %+v", after)
		}
		ax, ay := int(number(t, after["cursor_x"])), int(number(t, after["cursor_y"]))
		if abs(ax-bx) > 2 || abs(ay-by) > 2 {
			t.Fatalf("mismatch moved the cursor from (%d,%d) to (%d,%d)", bx, by, ax, ay)
		}
		t.Logf("mismatch: zero down/move/up, cursor unmoved (%d,%d)", ax, ay)
	})

	t.Run("matching_drag_releases", func(t *testing.T) {
		resetAndForeground(t)
		data, resp := rawCall(t, agenttools.Drag, map[string]any{
			"session_id": sessionID, "from": []int{fromX, fromY}, "to": []int{toX, toY},
			"screenshot_id": shot["screenshot_id"], "duration_ms": 200, "hold_ms": 50,
			"expect_window_title": "Yiuk Drag Test",
		})
		if !resp.OK {
			t.Fatalf("guarded matching drag failed: %+v", resp)
		}
		if released, _ := data["released"].(bool); !released {
			t.Fatalf("released != true: %+v", data)
		}
		st := readStats(t)
		if int(number(t, st["down"])) < 1 || int(number(t, st["move"])) < 1 || int(number(t, st["up"])) < 1 {
			t.Fatalf("fixture did not receive down/move/up: down=%v move=%v up=%v",
				st["down"], st["move"], st["up"])
		}
		if lb, _ := st["lbutton_down"].(bool); lb {
			t.Fatalf("physical left button still down after drag: %+v", st)
		}
		t.Logf("matching drag: down=%v move=%v up=%v released=true lbutton_down=false", st["down"], st["move"], st["up"])
	})

	t.Run("change_false_title_guard", func(t *testing.T) {
		resetAndForeground(t)
		data, resp := rawCall(t, agenttools.Drag, map[string]any{
			"session_id": sessionID, "from": []int{fromX, fromY}, "to": []int{toX, toY},
			"screenshot_id": shot["screenshot_id"], "duration_ms": 200, "hold_ms": 50,
			"expect_window_title": "Yiuk Drag Test",
		})
		if !resp.OK {
			t.Fatalf("title-guarded drag failed: %+v", resp)
		}
		if data["foreground_verified"] != true || data["verified"] != true {
			t.Fatalf("verified wrong: %+v", data)
		}
		if _, has := data["foreground_changed"]; has {
			t.Fatalf("no change requested, foreground_changed must be absent: %+v", data)
		}
		t.Logf("change=false: verified=true, no foreground_changed/after")
	})

	t.Run("change_true_changed", func(t *testing.T) {
		resetAndForeground(t)
		sendCommand(t, "arm-switch")
		waitEvent(t, 5*time.Second, func(e event) bool { return e["armed"] == true })
		data, resp := rawCall(t, agenttools.Drag, map[string]any{
			"session_id": sessionID, "from": []int{fromX, fromY}, "to": []int{toX, toY},
			"screenshot_id": shot["screenshot_id"], "duration_ms": 300, "hold_ms": 50,
			"expect_foreground_change": true,
		})
		if !resp.OK {
			t.Fatalf("change drag failed: %+v", resp)
		}
		if data["foreground_verified"] != true || data["foreground_changed"] != true || data["verified"] != true {
			t.Fatalf("controlled change should report changed=true/verified=true: %+v", data)
		}
		t.Logf("change=true(changed) response: %+v", data)
		if title, _ := data["foreground_title"].(string); !strings.Contains(title, "Yiuk Drag Test") {
			t.Fatalf("契约违反：foreground_title（操作前）应为 \"Yiuk Drag Test\"，实际 %q", title)
		}
	})

	t.Run("change_true_unchanged", func(t *testing.T) {
		resetAndForeground(t)
		data, resp := rawCall(t, agenttools.Drag, map[string]any{
			"session_id": sessionID, "from": []int{fromX, fromY}, "to": []int{toX, toY},
			"screenshot_id": shot["screenshot_id"], "duration_ms": 200, "hold_ms": 50,
			"expect_foreground_change": true,
		})
		if !resp.OK {
			t.Fatalf("change drag failed: %+v", resp)
		}
		if data["foreground_verified"] != true || data["foreground_changed"] != false || data["verified"] != false {
			t.Fatalf("unchanged foreground should report changed=false/verified=false: %+v", data)
		}
		t.Logf("change=true(unchanged) response: %+v", data)
		if title, _ := data["foreground_title"].(string); !strings.Contains(title, "Yiuk Drag Test") {
			t.Fatalf("契约违反：foreground_title（操作前）应为 \"Yiuk Drag Test\"，实际 %q", title)
		}
	})
}
