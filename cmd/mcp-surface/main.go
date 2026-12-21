// Command mcp-surface 校验一个已构建的 MCP 可执行文件暴露的工具面是否与代码一致。
//
// 存在的理由：2026-11-30 真机测试时，本机装的 yiuk-mcp.exe 是旧构建，
// 缺 save_template / click_target / template_id / pick / source / wait_until_found，
// 于是整条视觉链路被误判成"设备不支持"。代码对、装的是旧二进制，单测发现不了。
//
// 用法：
//
//	go run ./cmd/mcp-surface                          # 默认校验 bin/yiuk-mcp.exe
//	go run ./cmd/mcp-surface -exe C:/path/yiuk-mcp.exe
//	go run ./cmd/mcp-surface -json                    # 机器可读输出
//
// 退出码：0 = 工具面与契约一致；1 = 不一致（缺工具/缺字段）；2 = 无法启动或通信失败。
package main

import (
	"bufio"
	"encoding/json"
	"errors"
	"flag"
	"fmt"
	"io"
	"os"
	"os/exec"
	"path/filepath"
	"sort"
	"strings"
	"time"

	"agentremote/internal/mcpadapter"
)

const (
	defaultExe = "bin/yiuk-mcp.exe"
	// 启动 + 握手 + 列表，给足 30 秒；超过就当二进制作废。
	handshakeTimeout = 30 * time.Second
	protocolVersion  = "2025-06-18"
)

type rpcRequest struct {
	JSONRPC string `json:"jsonrpc"`
	ID      int    `json:"id,omitempty"`
	Method  string `json:"method"`
	Params  any    `json:"params,omitempty"`
}

type rpcError struct {
	Code    int    `json:"code"`
	Message string `json:"message"`
}

type rpcResponse struct {
	ID     int             `json:"id"`
	Result json.RawMessage `json:"result"`
	Error  *rpcError       `json:"error"`
}

type toolSummary struct {
	Name        string `json:"name"`
	InputSchema struct {
		Properties map[string]json.RawMessage `json:"properties"`
	} `json:"inputSchema"`
}

func main() {
	exe := flag.String("exe", defaultExe, "待校验的 MCP 可执行文件路径")
	asJSON := flag.Bool("json", false, "以 JSON 输出报告")
	flag.Parse()

	surface, err := inspect(*exe)
	if err != nil {
		fmt.Fprintf(os.Stderr, "mcp-surface: %v\n", err)
		os.Exit(2)
	}

	report := mcpadapter.CompareSurface(surface)
	if *asJSON {
		payload := map[string]any{
			"exe":            *exe,
			"ok":             report.OK(),
			"actual_count":   report.ActualCount,
			"expected_count": mcpadapter.ExpectedToolCount(),
			"missing":        report.Missing,
			"unexpected":     report.Unexpected,
			"missing_fields": report.MissingFields,
		}
		encoded, _ := json.MarshalIndent(payload, "", "  ")
		fmt.Println(string(encoded))
	} else {
		printReport(*exe, report)
	}
	if !report.OK() {
		os.Exit(1)
	}
}

func printReport(exe string, report mcpadapter.SurfaceReport) {
	fmt.Printf("exe: %s\n", exe)
	fmt.Printf("tools: %d (期望 %d)\n", report.ActualCount, mcpadapter.ExpectedToolCount())
	if report.OK() {
		fmt.Println("surface OK: 工具名与关键入参字段全部匹配")
		return
	}
	for _, name := range report.Missing {
		fmt.Printf("  缺少工具: %s\n", name)
	}
	sort.Strings(report.Unexpected)
	for _, name := range report.Unexpected {
		fmt.Printf("  多出未登记的工具: %s\n", name)
	}
	names := make([]string, 0, len(report.MissingFields))
	for name := range report.MissingFields {
		names = append(names, name)
	}
	sort.Strings(names)
	for _, name := range names {
		fmt.Printf("  %s 缺少字段: %s\n", name, strings.Join(report.MissingFields[name], ", "))
	}
	fmt.Println("surface MISMATCH: 该二进制与 internal/mcpadapter/surface.go 不一致，请重新构建/安装")
}

// inspect 启动二进制、握手、拉工具列表，并抽成 name → properties 键。
func inspect(exe string) (map[string][]string, error) {
	resolved, err := resolveExe(exe)
	if err != nil {
		return nil, err
	}
	cmd := exec.Command(resolved)
	cmd.Env = append(os.Environ(), "YIUK_TOOL_PROFILE=full")
	stdin, err := cmd.StdinPipe()
	if err != nil {
		return nil, fmt.Errorf("open stdin: %w", err)
	}
	stdout, err := cmd.StdoutPipe()
	if err != nil {
		return nil, fmt.Errorf("open stdout: %w", err)
	}
	cmd.Stderr = io.Discard // 服务端日志走 stderr，不干扰协议通道
	if err := cmd.Start(); err != nil {
		return nil, fmt.Errorf("start %s: %w", resolved, err)
	}
	defer func() {
		_ = stdin.Close()
		_ = cmd.Process.Kill()
		_, _ = cmd.Process.Wait()
	}()

	reader := bufio.NewReaderSize(stdout, 1<<20)
	if err := send(stdin, rpcRequest{JSONRPC: "2.0", ID: 1, Method: "initialize", Params: map[string]any{
		"protocolVersion": protocolVersion,
		"capabilities":    map[string]any{},
		"clientInfo":      map[string]any{"name": "mcp-surface", "version": "1"},
	}}); err != nil {
		return nil, fmt.Errorf("send initialize: %w", err)
	}
	if _, err := readResponse(reader, 1); err != nil {
		return nil, fmt.Errorf("initialize: %w", err)
	}
	if err := send(stdin, rpcRequest{JSONRPC: "2.0", Method: "notifications/initialized"}); err != nil {
		return nil, fmt.Errorf("send initialized: %w", err)
	}
	if err := send(stdin, rpcRequest{JSONRPC: "2.0", ID: 2, Method: "tools/list"}); err != nil {
		return nil, fmt.Errorf("send tools/list: %w", err)
	}
	raw, err := readResponse(reader, 2)
	if err != nil {
		return nil, fmt.Errorf("tools/list: %w", err)
	}

	var listed struct {
		Tools []toolSummary `json:"tools"`
	}
	if err := json.Unmarshal(raw, &listed); err != nil {
		return nil, fmt.Errorf("decode tools/list result: %w", err)
	}
	surface := make(map[string][]string, len(listed.Tools))
	for _, tool := range listed.Tools {
		keys := make([]string, 0, len(tool.InputSchema.Properties))
		for key := range tool.InputSchema.Properties {
			keys = append(keys, key)
		}
		sort.Strings(keys)
		surface[tool.Name] = keys
	}
	return surface, nil
}

func resolveExe(exe string) (string, error) {
	if info, err := os.Stat(exe); err == nil && !info.IsDir() {
		absolute, err := filepath.Abs(exe)
		if err != nil {
			return exe, nil
		}
		return absolute, nil
	}
	if found, err := exec.LookPath(exe); err == nil {
		return found, nil
	}
	return "", fmt.Errorf("找不到 MCP 可执行文件 %q；用 -exe 指定（例如 ~/.pi/agent/bin/yiuk-mcp.exe）", exe)
}

func send(stdin io.Writer, request rpcRequest) error {
	encoded, err := json.Marshal(request)
	if err != nil {
		return err
	}
	encoded = append(encoded, '\n')
	_, err = stdin.Write(encoded)
	return err
}

// readResponse 读到指定 id 的响应为止（服务端可能先发日志或通知帧）。
func readResponse(reader *bufio.Reader, id int) (json.RawMessage, error) {
	deadline := time.Now().Add(handshakeTimeout)
	for time.Now().Before(deadline) {
		line, err := reader.ReadBytes('\n')
		if err != nil {
			if errors.Is(err, io.EOF) {
				return nil, errors.New("对端在应答前关闭了连接（二进制可能是旧版或启动失败）")
			}
			return nil, err
		}
		line = []byte(strings.TrimSpace(string(line)))
		if len(line) == 0 {
			continue
		}
		var response rpcResponse
		if err := json.Unmarshal(line, &response); err != nil {
			continue // 非 JSON 帧（例如误写到 stdout 的日志），跳过
		}
		if response.ID != id {
			continue
		}
		if response.Error != nil {
			return nil, fmt.Errorf("platform error %d: %s", response.Error.Code, response.Error.Message)
		}
		return response.Result, nil
	}
	return nil, errors.New("等待应答超时")
}
