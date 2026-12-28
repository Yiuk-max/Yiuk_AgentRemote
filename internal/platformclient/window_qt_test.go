//go:build windows

package platformclient_test

import (
	"bufio"
	"bytes"
	"context"
	"encoding/json"
	"fmt"
	"image/png"
	"os"
	"os/exec"
	"path/filepath"
	"strconv"
	"strings"
	"testing"
	"time"

	"agentremote/internal/agenttools"
	"agentremote/internal/platformclient"
	"github.com/modelcontextprotocol/go-sdk/mcp"
)

// Opt-in: shipped MCP over stdio -> loopback gateway/core or HTTP bridge -> actual Qt
// MainWindow dispatcher -> a separate Win32 fixture. Never use an existing identity.
func TestWindowMCPQtEndToEnd(t *testing.T) {
	build := os.Getenv("YIUK_WINDOW_QT_BUILD")
	if build == "" {
		t.Skip("set YIUK_WINDOW_QT_BUILD to a Qt test build with Qt DLLs on PATH")
	}
	exerciseWindowMCP(t, build, startPlatform(t))
}

func exerciseWindowMCP(t *testing.T, build, address string) {
	root := t.TempDir()
	ctx, cancel := context.WithTimeout(context.Background(), 55*time.Second)
	defer cancel()
	launch := func(name string, args ...string) *exec.Cmd {
		t.Helper()
		source := filepath.Join(build, name+".exe")
		if name == "yiuk-mcp" && os.Getenv("YIUK_WINDOW_MCP_EXE") != "" {
			source = os.Getenv("YIUK_WINDOW_MCP_EXE")
		}
		binary, err := os.ReadFile(source)
		if err != nil {
			t.Fatal(err)
		}
		dir := filepath.Join(root, name)
		if err = os.MkdirAll(filepath.Join(dir, "data"), 0700); err != nil {
			t.Fatal(err)
		}
		target := filepath.Join(dir, name+".exe")
		if err = os.WriteFile(target, binary, 0700); err != nil {
			t.Fatal(err)
		}
		cmd := exec.CommandContext(ctx, target, args...)
		cmd.Dir = dir
		cmd.Env = append(os.Environ(), "LOCALAPPDATA="+dir, "APPDATA="+dir,
			"YIUK_PLATFORM_ADDRESS="+strings.TrimPrefix(address, "ws://"), "YIUK_PLATFORM_PASSWORD="+playerPassword,
			"YIUK_QUESTION_LOCAL=0", "YIUK_QUESTION_CONTROL=", "QT_QPA_PLATFORM=windows")
		return cmd
	}
	start := func(cmd *exec.Cmd) *bufio.Scanner {
		t.Helper()
		output, err := cmd.StdoutPipe()
		if err != nil {
			t.Fatal(err)
		}
		if err = cmd.Start(); err != nil {
			t.Fatal(err)
		}
		t.Cleanup(func() { _ = cmd.Process.Kill(); _ = cmd.Wait() })
		return bufio.NewScanner(output)
	}
	device := launch("yiuk-question-interop")
	// Direct sessions open the same activity panel as production. Without it a modal
	// installation warning interrupts the device's initial session notification.
	panel, err := os.ReadFile(filepath.Join(build, "yiuk-activity-panel.exe"))
	if err != nil {
		t.Fatal(err)
	}
	if err = os.WriteFile(filepath.Join(device.Dir, "yiuk-activity-panel.exe"), panel, 0700); err != nil {
		t.Fatal(err)
	}
	events := start(device)
	var ready struct {
		Ready    bool   `json:"ready"`
		ID       string `json:"device_id"`
		Password string `json:"password"`
		Error    string `json:"platform_error"`
	}
	for events.Scan() {
		if json.Unmarshal(events.Bytes(), &ready) != nil {
			continue
		}
		if ready.Error != "" {
			t.Fatalf("Qt registration: %s", ready.Error)
		}
		if ready.Ready {
			break
		}
	}
	if !ready.Ready || ready.ID == "" || ready.Password == "" {
		t.Fatal("isolated Qt client did not register")
	}
	fixture := launch("yiuk-windowcontrols-test", "--fixture")
	in, err := fixture.StdinPipe()
	if err != nil {
		t.Fatal(err)
	}
	report := start(fixture)
	if !report.Scan() {
		t.Fatal("no Win32 test fixture")
	}
	handle := strings.TrimSpace(report.Text())
	if id, err := strconv.ParseUint(handle, 10, 64); err != nil || id == 0 {
		t.Fatal("fixture did not return a handle")
	}
	operator := launch("yiuk-mcp")
	config, err := json.Marshal(platformclient.Config{Address: address, OperatorPassword: playerPassword, AllowPlaintext: true, TimeoutSeconds: 20})
	if err != nil {
		t.Fatal(err)
	}
	if err = os.WriteFile(filepath.Join(operator.Dir, "data", "platform-client.json"), config, 0600); err != nil {
		t.Fatal(err)
	}
	client := mcp.NewClient(&mcp.Implementation{Name: "window-e2e", Version: "test"}, nil)
	cs, err := client.Connect(ctx, &mcp.CommandTransport{Command: operator, TerminateDuration: time.Second}, nil)
	if err != nil {
		t.Fatal(err)
	}
	defer cs.Close()
	type M = map[string]any
	var session string
	call := func(name string, args M, expected string) M {
		t.Helper()
		if session != "" {
			args["session_id"] = session
		}
		result, err := cs.CallTool(ctx, &mcp.CallToolParams{Name: name, Arguments: args})
		if err != nil {
			t.Fatal(err)
		}
		var response struct {
			OK      bool   `json:"ok"`
			Code    string `json:"code"`
			Data    M      `json:"data"`
			Message string `json:"message"`
		}
		if len(result.Content) == 0 || json.Unmarshal([]byte(result.Content[0].(*mcp.TextContent).Text), &response) != nil {
			t.Fatalf("%s: invalid envelope", name)
		}
		if response.Code != expected || response.OK != (expected == "OK") || result.IsError == response.OK {
			t.Fatalf("%s: got %s, expected %s: %s", name, response.Code, expected, response.Message)
		}
		if args["screenshot"] == true && response.OK {
			if len(result.Content) != 2 {
				t.Fatal("missing MCP window image")
			}
			img, ok := result.Content[1].(*mcp.ImageContent)
			if !ok || img.MIMEType != "image/png" {
				t.Fatal("window image was not PNG")
			}
			decoded, err := png.Decode(bytes.NewReader(img.Data))
			if err != nil || decoded.Bounds().Dx() != 320 || response.Data["path"] != nil || response.Data["screenshot_id"] != nil {
				t.Fatal("bad window image or leaked transport fields")
			}
		}
		t.Logf("%s: %s", name, response.Code)
		return response.Data
	}
	req := M{"device_id": ready.ID, "purpose": "isolated window fixture test", "temporary_password": ready.Password}
	connected := call(agenttools.RequestConnection, req, "OK")
	session, _ = connected["session_id"].(string)
	if session == "" {
		t.Fatal("no session")
	}
	pid := fixture.Process.Pid
	inspect := func() M {
		return call(agenttools.InspectWindow, M{"handle": handle, "pid": pid, "screenshot": true, "max_width": 320}, "OK")
	}
	refs := func(data M) map[string]string {
		t.Helper()
		ids := map[string]string{}
		for _, raw := range data["elements"].([]any) {
			row := raw.(M)
			ids[row["automation_id"].(string)] = row["element"].(string)
		}
		if ids["104"] != "" || ids["101"] == "" || ids["102"] == "" || ids["103"] == "" || ids["101"] == ids["102"] {
			t.Fatalf("unexpected fixture ids: %v", ids)
		}
		return ids
	}
	call(agenttools.InspectWindow, M{"handle": handle, "pid": pid + 1}, "WINDOW_UNAVAILABLE")
	first := inspect()
	ids := refs(first)
	if first["marked_count"].(float64) < 3 {
		t.Fatal("missing numbered controls")
	}
	action := M{"snapshot_id": first["snapshot_id"], "element": ids["102"], "action": "invoke"}
	call(agenttools.ActOnElement, action, "OK")
	call(agenttools.ActOnElement, action, "STALE_ELEMENT")
	second := inspect()
	ids = refs(second)
	batch := call(agenttools.RunSteps, M{"snapshot_id": second["snapshot_id"], "steps": []M{
		{"action": "set_value", "element": ids["103"], "value": "Yiuk 测试", "wait_for": "Save"},
		{"action": "invoke", "element": ids["102"], "expect": "Save"},
	}, "observe": true}, "OK")
	observation, ok := batch["observation"].(M)
	if !ok || observation["diff"] == nil || batch["completed"] != float64(2) {
		t.Fatal("missing batch progress/observation")
	}
	call(agenttools.Scroll, M{"snapshot_id": observation["snapshot_id"], "direction": "down", "ticks": 2}, "OK")
	third := inspect()
	call(agenttools.Scroll, M{"snapshot_id": third["snapshot_id"], "direction": "right", "ticks": 1, "x": 300, "y": 50}, "OK")
	moved := call(agenttools.WindowAction, M{"action": "frame", "handle": handle, "pid": pid, "x": 40, "y": 30, "width": 410, "height": 260}, "OK")
	if moved["verified"] != true {
		t.Fatal("frame change not verified")
	}
	last := inspect()
	ids = refs(last)
	failed := call(agenttools.RunSteps, M{"snapshot_id": last["snapshot_id"], "steps": []M{
		{"action": "invoke", "element": ids["102"], "expect": "Does not exist"},
		{"action": "invoke", "element": ids["101"]},
	}}, "CONDITION_NOT_MET")
	if failed["phase"] != "expect" || failed["failed_step"] != float64(1) || len(failed["results"].([]any)) != 1 {
		t.Fatal("missing failure progress")
	}
	if _, err = fmt.Fprintln(in, "status"); err != nil || !report.Scan() || report.Text() != "3 -240 120 1" {
		t.Fatalf("Win32 fixture received incorrect clicks, wheel or text: %q", report.Text())
	}
	t.Log("fixture confirmed 3 exact clicks, vertical -240, horizontal +120, Unicode value")
	call(agenttools.CloseSession, M{}, "OK")
	fmt.Fprintln(in, "quit")
}
