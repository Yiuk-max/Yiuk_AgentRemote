package localbridge

import (
	"bytes"
	"context"
	"crypto/sha256"
	"encoding/base64"
	"encoding/hex"
	"encoding/json"
	"io"
	"net/http"
	"strings"

	"agentremote/internal/agenttools"
)

// 本机模式的推送截图读取：Qt 本地桥在活动会话期间同样把最新帧缓存在内存，
// 这组方法让 get_pushed_screenshot 在本地与远程模式下语义一致。

type localPushedMeta struct {
	FrameID      string `json:"frame_id"`
	Sequence     uint64 `json:"sequence"`
	Format       string `json:"format"`
	Width        int    `json:"width"`
	Height       int    `json:"height"`
	ScreenLeft   int    `json:"screen_left"`
	ScreenTop    int    `json:"screen_top"`
	ScreenWidth  int    `json:"screen_width"`
	ScreenHeight int    `json:"screen_height"`
	Scope        string `json:"scope"`
	SizeBytes    int64  `json:"size_bytes"`
	SHA256       string `json:"sha256"`
	CapturedAt   int64  `json:"captured_at"`
	ReceivedAt   int64  `json:"received_at"`
	VerifiedAt   int64  `json:"verified_at"`
}

func (m localPushedMeta) agenttoolsMeta() agenttools.PushedScreenshotMeta {
	return agenttools.PushedScreenshotMeta{
		FrameID: m.FrameID, Sequence: m.Sequence, Format: m.Format,
		Width: m.Width, Height: m.Height, ScreenLeft: m.ScreenLeft, ScreenTop: m.ScreenTop,
		ScreenWidth: m.ScreenWidth, ScreenHeight: m.ScreenHeight, Scope: m.Scope,
		SizeBytes: m.SizeBytes, SHA256: m.SHA256, CapturedAt: m.CapturedAt,
		ReceivedAt: m.ReceivedAt, VerifiedAt: m.VerifiedAt,
	}
}

type localPushedSnapshot struct {
	Status         string           `json:"status"`
	LatestSequence uint64           `json:"latest_sequence"`
	AgeMS          int64            `json:"age_ms"`
	Stale          bool             `json:"stale"`
	Screenshot     *localPushedMeta `json:"screenshot"`
}

// QueryPushedScreenshot 通过本地桥查询 Qt 内存中的最新帧元数据。
func (c *Client) QueryPushedScreenshot(ctx context.Context, sessionID string, afterSequence uint64) (agenttools.PushedScreenshotSnapshot, error) {
	input, err := json.Marshal(map[string]any{"session_id": sessionID, "after_sequence": afterSequence})
	if err != nil {
		return agenttools.PushedScreenshotSnapshot{}, &agenttools.Error{Code: "INTERNAL", Message: "could not encode local screenshot query"}
	}
	raw, err := c.Invoke(ctx, agenttools.Request{Name: "get_pushed_screenshot", Input: input})
	if err != nil {
		return agenttools.PushedScreenshotSnapshot{}, mapLocalUnsupported(err)
	}
	encoded, err := json.Marshal(raw)
	if err != nil {
		return agenttools.PushedScreenshotSnapshot{}, &agenttools.Error{Code: "LOCAL_BRIDGE_ERROR", Message: "Qt bridge returned malformed pushed screenshot metadata"}
	}
	var snapshot localPushedSnapshot
	if err := json.Unmarshal(encoded, &snapshot); err != nil {
		return agenttools.PushedScreenshotSnapshot{}, &agenttools.Error{Code: "LOCAL_BRIDGE_ERROR", Message: "Qt bridge returned malformed pushed screenshot metadata"}
	}
	result := agenttools.PushedScreenshotSnapshot{
		Status: snapshot.Status, LatestSequence: snapshot.LatestSequence,
		AgeMS: snapshot.AgeMS, Stale: snapshot.Stale,
	}
	if snapshot.Screenshot != nil {
		meta := snapshot.Screenshot.agenttoolsMeta()
		result.Frame = &meta
	}
	return result, nil
}

// FetchPushedScreenshot 通过本地桥从 Qt 内存取回最新帧字节。
func (c *Client) FetchPushedScreenshot(ctx context.Context, sessionID string) (agenttools.PushedScreenshotMeta, []byte, error) {
	body, _ := json.Marshal(map[string]any{"session_id": sessionID})
	httpReq, err := http.NewRequestWithContext(ctx, http.MethodPost, c.url+"/pushed-screenshot/fetch", bytes.NewReader(body))
	if err != nil {
		return agenttools.PushedScreenshotMeta{}, nil, &agenttools.Error{Code: "INTERNAL", Message: "could not create local pushed screenshot request"}
	}
	httpReq.Header.Set("Content-Type", "application/json")
	httpReq.Header.Set("Authorization", "Bearer "+c.token)
	response, err := c.http.Do(httpReq)
	if err != nil {
		return agenttools.PushedScreenshotMeta{}, nil, &agenttools.Error{Code: "LOCAL_CLIENT_UNAVAILABLE", Message: "Yiuk Qt client is not running or its local bridge is unavailable"}
	}
	defer response.Body.Close()
	data, err := io.ReadAll(io.LimitReader(response.Body, 8<<20))
	if err != nil {
		return agenttools.PushedScreenshotMeta{}, nil, &agenttools.Error{Code: "LOCAL_BRIDGE_ERROR", Message: "could not read pushed screenshot from Yiuk Qt client"}
	}
	var envelope struct {
		OK      bool            `json:"ok"`
		Code    string          `json:"code"`
		Message string          `json:"message"`
		Data    json.RawMessage `json:"data"`
	}
	if err := json.Unmarshal(data, &envelope); err != nil {
		return agenttools.PushedScreenshotMeta{}, nil, &agenttools.Error{Code: "LOCAL_BRIDGE_ERROR", Message: "Yiuk Qt client returned an invalid pushed screenshot result"}
	}
	if !envelope.OK {
		code := strings.TrimSpace(envelope.Code)
		if code == "" || code == "UNKNOWN_TOOL" {
			return agenttools.PushedScreenshotMeta{}, nil, &agenttools.Error{Code: "UNSUPPORTED_CLIENT",
				Message: "local Qt client does not support pushed screenshots", Hint: "upgrade the Qt client, or call screenshot instead"}
		}
		return agenttools.PushedScreenshotMeta{}, nil, &agenttools.Error{Code: code, Message: envelope.Message}
	}
	var payload struct {
		Screenshot *localPushedMeta `json:"screenshot"`
		Data       string           `json:"data"`
	}
	if err := json.Unmarshal(envelope.Data, &payload); err != nil || payload.Screenshot == nil {
		return agenttools.PushedScreenshotMeta{}, nil, &agenttools.Error{Code: "LOCAL_BRIDGE_ERROR", Message: "Qt bridge returned malformed pushed screenshot data"}
	}
	raw, err := base64.StdEncoding.DecodeString(payload.Data)
	if err != nil || len(raw) == 0 {
		return agenttools.PushedScreenshotMeta{}, nil, &agenttools.Error{Code: "FRAME_UNAVAILABLE", Message: "local pushed screenshot has no image bytes"}
	}
	meta := payload.Screenshot.agenttoolsMeta()
	if meta.SizeBytes > 0 && int64(len(raw)) != meta.SizeBytes {
		return agenttools.PushedScreenshotMeta{}, nil, &agenttools.Error{Code: "FRAME_UNAVAILABLE", Message: "local pushed screenshot size does not match metadata"}
	}
	if expected := strings.ToLower(strings.TrimSpace(meta.SHA256)); expected != "" {
		sum := sha256.Sum256(raw)
		if hex.EncodeToString(sum[:]) != expected {
			return agenttools.PushedScreenshotMeta{}, nil, &agenttools.Error{Code: "FRAME_UNAVAILABLE", Message: "local pushed screenshot checksum does not match"}
		}
	}
	meta.SizeBytes = int64(len(raw))
	return meta, raw, nil
}

func mapLocalUnsupported(err error) error {
	if toolErr, ok := err.(*agenttools.Error); ok && toolErr.Code == "UNKNOWN_TOOL" {
		return &agenttools.Error{Code: "UNSUPPORTED_CLIENT", Message: "local Qt client does not support pushed screenshots", Hint: "upgrade the Qt client, or call screenshot instead"}
	}
	return err
}
