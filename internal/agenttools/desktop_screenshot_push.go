package agenttools

import (
	"context"
	"fmt"
	"time"
)

// 本文件：设备主动推流截图的内部读取路径（不再是独立 MCP 工具）。
//
// 活动会话期间设备把整桌面推送到平台内存缓存；screenshot(marks=false) 优先从这里
// 取当前帧，省一次设备抓屏与文件下载。marks=true 或带 region 时仍走设备原生抓屏。

// PushedScreenshotMeta 是平台缓存中一张截图的元数据（不含像素）。
type PushedScreenshotMeta struct {
	FrameID      string `json:"frame_id"`
	Sequence     uint64 `json:"sequence"`
	Format       string `json:"format"`
	Width        int    `json:"width"`
	Height       int    `json:"height"`
	ScreenLeft   int    `json:"screen_left"`
	ScreenTop    int    `json:"screen_top"`
	ScreenWidth  int    `json:"screen_width"`
	ScreenHeight int    `json:"screen_height"`
	Scope        string `json:"scope,omitempty"`
	SizeBytes    int64  `json:"size_bytes"`
	SHA256       string `json:"sha256,omitempty"`
	CapturedAt   int64  `json:"captured_at,omitempty"`
	ReceivedAt   int64  `json:"received_at,omitempty"`
	VerifiedAt   int64  `json:"verified_at,omitempty"`
}

func (m PushedScreenshotMeta) geometry() screenGeometry {
	return screenGeometry{
		Left:         m.ScreenLeft,
		Top:          m.ScreenTop,
		ScreenWidth:  m.ScreenWidth,
		ScreenHeight: m.ScreenHeight,
		Width:        m.Width,
		Height:       m.Height,
	}
}

// PushedScreenshotSnapshot 是一次元数据查询的结果。
type PushedScreenshotSnapshot struct {
	Status         string // available / unchanged / no_new_frame / no_frame
	LatestSequence uint64
	AgeMS          int64
	Stale          bool
	Frame          *PushedScreenshotMeta
}

// PushedScreenshotFetcher 由能访问平台推送缓存的后端实现（平台客户端与本机桥）。
type PushedScreenshotFetcher interface {
	QueryPushedScreenshot(ctx context.Context, sessionID string, afterSequence uint64) (PushedScreenshotSnapshot, error)
	FetchPushedScreenshot(ctx context.Context, sessionID string) (PushedScreenshotMeta, []byte, error)
}

// tryPushedScreenshot 从平台推送缓存取当前最新帧。
//
// 返回 fallback=true 表示后端/设备/平台不支持或当前没有帧，调用方应回退到设备实时抓屏；
// 返回 err 表示校验失败，必须原样上报。
func (c *Core) tryPushedScreenshot(ctx context.Context, sessionID string) (any, []Image, bool, error) {
	fetcher, ok := c.backend.(PushedScreenshotFetcher)
	if !ok {
		return nil, nil, true, nil
	}
	snapshot, err := fetcher.QueryPushedScreenshot(ctx, sessionID, 0)
	if err != nil {
		if toolErr, ok := err.(*Error); ok {
			switch toolErr.Code {
			case "UNKNOWN_MESSAGE", "SCREEN_PUSH_UNSUPPORTED", "UNSUPPORTED_CLIENT", "UNSUPPORTED_PLATFORM":
				return nil, nil, true, nil
			}
		}
		return nil, nil, false, err
	}
	if snapshot.Status != "available" || snapshot.Frame == nil {
		return nil, nil, true, nil
	}
	meta, data, fetchErr := fetcher.FetchPushedScreenshot(ctx, sessionID)
	if fetchErr != nil {
		if isNoFrameError(fetchErr) {
			return nil, nil, true, nil
		}
		return nil, nil, false, fetchErr
	}
	if len(data) == 0 || meta.FrameID == "" {
		return nil, nil, true, nil
	}
	result, images, err := c.pushedScreenshotResult(sessionID, "updated", meta, data, snapshot)
	return result, images, false, err
}

func isNoFrameError(err error) bool {
	toolErr, ok := err.(*Error)
	return ok && toolErr.Code == "NO_FRAME"
}

func (c *Core) pushedScreenshotResult(sessionID, status string, meta PushedScreenshotMeta, data []byte, snapshot PushedScreenshotSnapshot) (any, []Image, error) {
	geometry := meta.geometry()
	c.desktop.remember(sessionID, screenshotRef{ID: meta.FrameID, Geometry: geometry})
	// 查询后、取图前帧可能已被新帧替换：以最终取到的帧为准。
	ageMS := snapshot.AgeMS
	stale := snapshot.Stale
	if snapshot.Frame == nil || snapshot.Frame.FrameID != meta.FrameID || snapshot.Frame.Sequence != meta.Sequence {
		status = "updated"
		ageMS = 0
		if meta.VerifiedAt > 0 {
			ageMS = time.Now().UnixMilli() - meta.VerifiedAt*1000
			if ageMS < 0 {
				ageMS = 0
			}
		}
		stale = ageMS > 3000
	}
	mimeType := "image/png"
	if meta.Format == "jpeg" || meta.Format == "jpg" {
		mimeType = "image/jpeg"
	}
	result := map[string]any{
		"session_id":      sessionID,
		"status":          status,
		"screenshot_id":   meta.FrameID,
		"sequence":        meta.Sequence,
		"latest_sequence": snapshot.LatestSequence,
		"format":          meta.Format,
		"size_bytes":      len(data),
		"width":           geometry.Width,
		"height":          geometry.Height,
		"screen_left":     geometry.Left,
		"screen_top":      geometry.Top,
		"screen_width":    geometry.ScreenWidth,
		"screen_height":   geometry.ScreenHeight,
		"captured_at":     meta.CapturedAt,
		"received_at":     meta.ReceivedAt,
		"verified_at":     meta.VerifiedAt,
		"age_ms":          ageMS,
		"stale":           stale,
		"push_source":     "platform",
		"model_capture":   true,
		"max_long_edge":   modelScreenshotMaxWidth,
		"marks":           false,
		"mark_source":     "none",
		"hint":            fmt.Sprintf("use screenshot_id=%s with x,y in click, drag or move_mouse; for marks/ROI/read_color call screenshot again", meta.FrameID),
	}
	if snapshot.LatestSequence < meta.Sequence {
		result["latest_sequence"] = meta.Sequence
	}
	if meta.SHA256 != "" {
		result["sha256"] = meta.SHA256
	}
	geometry.annotateCoordinates(result)
	return result, []Image{{MIMEType: mimeType, Data: data}}, nil
}
