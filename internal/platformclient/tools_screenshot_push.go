package platformclient

import (
	"context"
	"crypto/sha256"
	"encoding/hex"
	"sort"
	"strings"
	"time"

	"agentremote/internal/agenttools"
	"agentremote/internal/platform/protocol"
)

// 设备主动推流截图的平台客户端入口：
//   QueryPushedScreenshot 查询平台内存缓存中的最新帧元数据；
//   FetchPushedScreenshot 从平台内存缓存分块取回最新帧字节。
//
// 这两步都不访问设备（不触发 screen.capture，也不走 download_file）。

func pushedScreenshotMetaFromProtocol(meta *protocol.ScreenshotFrame) *agenttools.PushedScreenshotMeta {
	if meta == nil {
		return nil
	}
	return &agenttools.PushedScreenshotMeta{
		FrameID:      meta.FrameID,
		Sequence:     meta.Sequence,
		Format:       meta.Format,
		Width:        meta.Width,
		Height:       meta.Height,
		ScreenLeft:   meta.ScreenLeft,
		ScreenTop:    meta.ScreenTop,
		ScreenWidth:  meta.ScreenWidth,
		ScreenHeight: meta.ScreenHeight,
		Scope:        meta.Scope,
		SizeBytes:    meta.SizeBytes,
		SHA256:       meta.SHA256,
		CapturedAt:   meta.CapturedAt,
		ReceivedAt:   meta.ReceivedAt,
		VerifiedAt:   meta.VerifiedAt,
	}
}

// QueryPushedScreenshot 查询会话最新推送帧的元数据。
func (c *Client) QueryPushedScreenshot(ctx context.Context, sessionID string, afterSequence uint64) (agenttools.PushedScreenshotSnapshot, error) {
	if strings.TrimSpace(sessionID) == "" {
		return agenttools.PushedScreenshotSnapshot{}, &agenttools.Error{Code: "INVALID_ARGUMENT", Message: "session_id is required"}
	}
	response, err := c.sendRequest(ctx, protocol.Message{
		Type:          protocol.TypeGetPushedScreenshot,
		SessionID:     sessionID,
		AfterSequence: afterSequence,
	}, func(message protocol.Message) bool {
		return message.Type == protocol.TypePushedScreenshot
	})
	if err != nil {
		if toolErr, ok := err.(*agenttools.Error); ok && toolErr.Code == "UNKNOWN_MESSAGE" {
			return agenttools.PushedScreenshotSnapshot{}, &agenttools.Error{
				Code:    "UNSUPPORTED_PLATFORM",
				Message: "platform does not support pushed screenshots",
				Hint:    "update platform-core and platform-gateway to the same release, or call screenshot instead",
			}
		}
		return agenttools.PushedScreenshotSnapshot{}, err
	}
	return agenttools.PushedScreenshotSnapshot{
		Status:         response.Status,
		LatestSequence: response.LatestSequence,
		AgeMS:          response.AgeMS,
		Stale:          response.Stale,
		Frame:          pushedScreenshotMetaFromProtocol(response.Screenshot),
	}, nil
}

// FetchPushedScreenshot 从平台内存缓存分块取回该会话最新帧。
func (c *Client) FetchPushedScreenshot(ctx context.Context, sessionID string) (agenttools.PushedScreenshotMeta, []byte, error) {
	if strings.TrimSpace(sessionID) == "" {
		return agenttools.PushedScreenshotMeta{}, nil, &agenttools.Error{Code: "INVALID_ARGUMENT", Message: "session_id is required"}
	}
	requestID := randomID()
	c.cacheMu.Lock()
	if c.pushedFetches == nil {
		c.pushedFetches = make(map[string]struct{})
	}
	c.pushedFetches[requestID] = struct{}{}
	c.cacheMu.Unlock()
	defer func() {
		c.cacheMu.Lock()
		delete(c.cachedPushed, requestID)
		delete(c.pushedFetches, requestID)
		c.cacheMu.Unlock()
	}()
	response, err := c.sendStreamingRequest(ctx, protocol.Message{
		Type:      protocol.TypeFetchPushedScreenshot,
		SessionID: sessionID,
		RequestID: requestID,
	}, nil, func(message protocol.Message) bool {
		return message.Type == protocol.TypePushedScreenshotResult && message.RequestID == requestID
	}, c.requestTimeout())
	if err != nil {
		if toolErr, ok := err.(*agenttools.Error); ok && toolErr.Code == "UNKNOWN_MESSAGE" {
			return agenttools.PushedScreenshotMeta{}, nil, &agenttools.Error{
				Code:    "UNSUPPORTED_PLATFORM",
				Message: "platform does not support pushed screenshots",
			}
		}
		return agenttools.PushedScreenshotMeta{}, nil, err
	}
	if response.Status == "no_frame" {
		return agenttools.PushedScreenshotMeta{}, nil, &agenttools.Error{Code: "NO_FRAME", Message: "no pushed screenshot frame is available"}
	}
	if response.Status != "succeeded" {
		return agenttools.PushedScreenshotMeta{}, nil, &agenttools.Error{Code: "FRAME_UNAVAILABLE", Message: "platform could not return the pushed screenshot"}
	}
	meta := pushedScreenshotMetaFromProtocol(response.Screenshot)
	if meta == nil || meta.FrameID == "" {
		return agenttools.PushedScreenshotMeta{}, nil, &agenttools.Error{Code: "FRAME_UNAVAILABLE", Message: "platform returned no screenshot metadata"}
	}
	data, ok := c.takePushedScreenshotChunks(requestID)
	if !ok || len(data) == 0 {
		return agenttools.PushedScreenshotMeta{}, nil, &agenttools.Error{Code: "FRAME_UNAVAILABLE", Message: "platform returned no image bytes"}
	}
	if response.FileSize > 0 && int64(len(data)) != response.FileSize {
		return agenttools.PushedScreenshotMeta{}, nil, &agenttools.Error{Code: "FRAME_UNAVAILABLE", Message: "pushed screenshot size does not match the platform result"}
	}
	expected := strings.ToLower(strings.TrimSpace(response.FileSHA256))
	if expected == "" {
		expected = strings.ToLower(meta.SHA256)
	}
	if expected != "" {
		sum := sha256.Sum256(data)
		if hex.EncodeToString(sum[:]) != expected {
			return agenttools.PushedScreenshotMeta{}, nil, &agenttools.Error{Code: "FRAME_UNAVAILABLE", Message: "pushed screenshot checksum does not match"}
		}
	}
	meta.Format = strings.ToLower(meta.Format)
	meta.SizeBytes = int64(len(data))
	return *meta, data, nil
}

// requestTimeout 与默认工具请求超时保持一致。
func (c *Client) requestTimeout() time.Duration {
	return time.Duration(c.config.TimeoutSeconds) * time.Second
}

func (c *Client) takePushedScreenshotChunks(requestID string) ([]byte, bool) {
	c.cacheMu.Lock()
	defer c.cacheMu.Unlock()
	cache, ok := c.cachedPushed[requestID]
	if !ok || cache == nil || len(cache.chunks) == 0 {
		return nil, false
	}
	sequences := make([]uint64, 0, len(cache.chunks))
	for sequence := range cache.chunks {
		sequences = append(sequences, sequence)
	}
	sort.Slice(sequences, func(i, j int) bool { return sequences[i] < sequences[j] })
	// 平台分块从 1 开始连续；缺块或乱序直接判为不可用，不能把截断的图像交给模型。
	for index, sequence := range sequences {
		if sequence != uint64(index+1) {
			return nil, false
		}
	}
	total := 0
	for _, sequence := range sequences {
		total += len(cache.chunks[sequence])
	}
	data := make([]byte, 0, total)
	for _, sequence := range sequences {
		data = append(data, cache.chunks[sequence]...)
	}
	return data, true
}
