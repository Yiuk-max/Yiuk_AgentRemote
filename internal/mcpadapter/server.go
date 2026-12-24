// Package mcpadapter 将 agenttools 工具接口适配为 MCP 服务。
package mcpadapter

import (
	"context"
	"encoding/json"
	"fmt"
	"os"

	"agentremote/internal/agenttools"
	"github.com/modelcontextprotocol/go-sdk/mcp"
)

// NewServer 将 agenttools 中的工具目录注册为 MCP 服务，并转换工具调用及其返回值。
//
// handler 的签名是固定的，拿不到工具名，所以用闭包工厂：每注册一个工具就生成一个
// “记住自己叫什么”的 handler，避免给每个工具各写一份几乎相同的样板代码。
func newServer(core *agenttools.Core, specs []agenttools.ToolSpec, hideRoutingDetails bool) *mcp.Server {
	server := mcp.NewServer(&mcp.Implementation{Name: "agentremote", Version: "0.1.0"}, nil)
	newHandler := func(toolName string) mcp.ToolHandler {
		return func(ctx context.Context, req *mcp.CallToolRequest) (*mcp.CallToolResult, error) {
			response := core.Call(ctx, toolName, req.Params.Arguments)
			if hideRoutingDetails && toolName == agenttools.FindOnScreen {
				response.Data = hideFindRoutingDetails(response.Data)
			}
			var textOut string
			if hideRoutingDetails {
				if compact, ok := agenttools.CompactResponseText(response); ok {
					textOut = compact
				}
			}
			if textOut == "" {
				content, err := json.Marshal(response)
				if err != nil {
					return nil, fmt.Errorf("encode tool response: %w", err)
				}
				textOut = string(content)
			}
			contents := []mcp.Content{&mcp.TextContent{Text: textOut}}
			for _, image := range response.Images {
				contents = append(contents, &mcp.ImageContent{MIMEType: image.MIMEType, Data: image.Data})
			}
			return &mcp.CallToolResult{
				Content:           contents,
				StructuredContent: response,
				IsError:           !response.OK,
			}, nil
		}
	}
	for _, spec := range specs {
		server.AddTool(&mcp.Tool{
			Name:         spec.Name,
			Description:  spec.Description,
			InputSchema:  spec.InputSchema,
			OutputSchema: spec.OutputSchema,
			Annotations: &mcp.ToolAnnotations{
				ReadOnlyHint:    spec.Annotations.ReadOnly,
				DestructiveHint: spec.Annotations.Destructive,
				IdempotentHint:  spec.Annotations.Idempotent,
				OpenWorldHint:   spec.Annotations.OpenWorld,
			},
		}, newHandler(spec.Name))
	}

	return server
}

// The default computer-use profile returns the selected target and its safe
// next step without exposing which internal locator supplied the result.
func hideFindRoutingDetails(data any) any {
	result, ok := data.(map[string]any)
	if !ok {
		return data
	}
	for _, key := range []string{"source", "requested_source", "ocr_language", "ocr_note", "visited_nodes"} {
		delete(result, key)
	}
	if matches, ok := result["matches"].([]map[string]any); ok {
		for _, match := range matches {
			delete(match, "source")
		}
	}
	return result
}

// NewServer 保留完整工具面，供契约测试、诊断和显式 full 配置使用。
func NewServer(core *agenttools.Core) *mcp.Server {
	return newServer(core, core.Tools(), false)
}

// NewServerWithProfile 按模型工具面创建服务。
func NewServerWithProfile(core *agenttools.Core, profile string) (*mcp.Server, error) {
	specs, err := core.ToolsForProfile(profile)
	if err != nil {
		return nil, err
	}
	return newServer(core, specs, profile != agenttools.ToolProfileFull), nil
}

// Run 通过标准输入输出启动 MCP 服务，直到上下文取消或传输发生错误。
func Run(ctx context.Context, core *agenttools.Core) error {
	profile := os.Getenv("YIUK_TOOL_PROFILE")
	if profile == "" {
		profile = agenttools.ToolProfileComputerUse
	}
	server, err := NewServerWithProfile(core, profile)
	if err != nil {
		return err
	}
	return server.Run(ctx, &mcp.StdioTransport{})
}
