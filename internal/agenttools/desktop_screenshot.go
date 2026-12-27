package agenttools

import (
	"context"
	"encoding/json"
	"fmt"
	"os"
	"strconv"
	"strings"
	"sync"
	"time"
)

// nativeScreenshotOperation 是设备端注册的原生抓屏操作名。
// 与 MCP 侧 23 个工具名无关：它是协议层的内部操作，不直接暴露给 Agent。
const nativeScreenshotOperation = "screen.capture"

// nativeScreenshotTimeoutSeconds 覆盖一次抓屏（含设备排队与 PNG 编码），
// 上限受平台侧原生操作 25 秒的硬限制约束。
const nativeScreenshotTimeoutSeconds = 20
const modelScreenshotMaxWidth = 1280

// nativeScreenshotReleaseOperation 让设备删除一张已经取走的临时截图。
// 这是纯清理动作：失败只影响磁盘占用，绝不影响工具结果。
const nativeScreenshotReleaseOperation = "screen.release"

const nativeReleaseTimeoutSeconds = 5

// BinaryDownloader 是可选的后端能力：把远端文件直接读进内存，不落本地临时文件。
//
// 截屏是纯二进制、用完即弃的载荷，走文件下载只为复用分块/校验/断线语义；
// 再写一次本地文件、fsync、原子改名、读回内存纯属固定开销。实现该接口的
// 后端（当前是平台客户端）可以让 take_screenshot 直接在内存里拿到 PNG 字节。
type BinaryDownloader interface {
	DownloadBytes(ctx context.Context, sessionID, remotePath string) ([]byte, error)
}

// nativeCapture 是 screen.capture 返回的业务数据。
// 几何字段最终映射到 screenGeometry，两条路径（原生 / 脚本）共用后续逻辑。
type nativeCapture struct {
	ScreenshotID string
	Path         string
	Format       string
	Geometry     screenGeometry
	Marks        bool
	MarkedCount  int
	UIAAvailable bool
	MarkSource   string
	MarksList    []screenMark
}

// UnmarshalJSON 兼容两种坐标键名：客户端原生信封用 screen_left / screen_top，
// 旧脚本路径用 left / top；两者语义相同，都必须落到同一个 screenGeometry，
// 否则负的虚拟桌面原点会在原生路径上被静默丢掉。
func (n *nativeCapture) UnmarshalJSON(data []byte) error {
	var wire struct {
		ScreenshotID string       `json:"screenshot_id"`
		Path         string       `json:"path"`
		Format       string       `json:"format"`
		Marks        bool         `json:"marks"`
		MarkedCount  int          `json:"marked_count"`
		UIAAvailable bool         `json:"uia_available"`
		MarkSource   string       `json:"mark_source"`
		MarksList    []screenMark `json:"marks_list"`
		ScreenLeft   *int         `json:"screen_left"`
		Left         *int         `json:"left"`
		ScreenTop    *int         `json:"screen_top"`
		Top          *int         `json:"top"`
		ScreenWidth  int          `json:"screen_width"`
		ScreenHeight int          `json:"screen_height"`
		Width        int          `json:"width"`
		Height       int          `json:"height"`
	}
	if err := json.Unmarshal(data, &wire); err != nil {
		return err
	}
	n.ScreenshotID = wire.ScreenshotID
	n.Path = wire.Path
	n.Format = wire.Format
	n.Marks = wire.Marks
	n.MarkedCount = wire.MarkedCount
	n.UIAAvailable = wire.UIAAvailable
	n.MarkSource = wire.MarkSource
	n.MarksList = wire.MarksList
	n.Geometry = screenGeometry{
		ScreenWidth:  wire.ScreenWidth,
		ScreenHeight: wire.ScreenHeight,
		Width:        wire.Width,
		Height:       wire.Height,
	}
	if wire.ScreenLeft != nil {
		n.Geometry.Left = *wire.ScreenLeft
	} else if wire.Left != nil {
		n.Geometry.Left = *wire.Left
	}
	if wire.ScreenTop != nil {
		n.Geometry.Top = *wire.ScreenTop
	} else if wire.Top != nil {
		n.Geometry.Top = *wire.Top
	}
	return nil
}

func (c *Core) takeScreenshot(ctx context.Context, raw json.RawMessage) (any, []Image, error) {
	var input struct {
		SessionID string  `json:"session_id"`
		MaxWidth  int     `json:"max_width"`
		Format    string  `json:"format"`
		Region    []int   `json:"region"`
		Scale     float64 `json:"scale"`
	}
	if err := decodeArguments(raw, &input); err != nil {
		return nil, nil, err
	}
	if input.Format == "" {
		input.Format = "png"
	}

	// region 是最近一张截图坐标里的裁剪区（右下开区间）；scale 是相对裁剪区物理像素的倍率。
	// 只在有 region 时生效；没有 region 时保留原有的 max_width 行为，二者互斥。
	hasRegion := len(input.Region) > 0
	if hasRegion {
		latest, ok := c.desktop.latest(input.SessionID)
		if err := validateCaptureRegion(input.MaxWidth, input.Region, latest.Geometry, ok); err != nil {
			return nil, nil, err
		}
	} else if input.MaxWidth == 0 {
		input.MaxWidth = defaultScreenshotMaxWidth
	}
	if input.Scale == 0 {
		input.Scale = 1.0
	}

	// 新客户端优先走原生通道：抓屏、裁剪、缩放、写盘都在客户端内部完成，
	// 会话级互斥与 500ms 最小间隔也由客户端负责，不再启动 PowerShell。
	if shot, ok, err := c.tryNativeScreenshot(ctx, input.SessionID, input.MaxWidth, input.Format,
		input.Region, input.Scale, false, false); err != nil {
		return nil, nil, err
	} else if ok {
		return c.finishScreenshot(ctx, input.SessionID, shot.Path, shot.Geometry, shot.ScreenshotID,
			shot.Format, "native")
	}

	// region 裁剪只在原生通道（Qt 客户端）内完成；旧客户端 / 本地后端没有这个能力，
	// 明确拒绝而不是悄悄退回整屏截图，否则返回的几何和调用方请求的坐标系对不上。
	if hasRegion {
		return nil, nil, &Error{
			Code:    "UNSUPPORTED_CLIENT",
			Message: "device does not support region cropping; the region parameter requires the native screen.capture channel",
			Hint:    "升级 Qt 客户端，或去掉 region 改用 max_width 抓整屏",
		}
	}

	// 旧客户端 / 本地后端：沿用脚本抓屏（Path 由设备上的 PowerShell 写出）。
	release, err := c.acquireScreenshotSlot(ctx, input.SessionID)
	if err != nil {
		return nil, nil, err
	}
	defer release()
	script := strings.NewReplacer("{{MAX_WIDTH}}", strconv.Itoa(input.MaxWidth), "{{FORMAT}}", input.Format).Replace(screenshotScript)
	output, err := c.runDesktopScript(ctx, input.SessionID, script, screenshotTimeoutSeconds)
	if err != nil {
		return nil, nil, err
	}
	var shot struct {
		Path string `json:"path"`
		screenGeometry
	}
	if err := json.Unmarshal([]byte(output), &shot); err != nil || shot.Path == "" || shot.Width <= 0 || shot.Height <= 0 || shot.ScreenWidth <= 0 || shot.ScreenHeight <= 0 {
		return nil, nil, &Error{Code: "SCREENSHOT_FAILED", Message: "device returned an unexpected screenshot result"}
	}
	return c.finishScreenshot(ctx, input.SessionID, shot.Path, shot.screenGeometry, "", input.Format, "script")
}

// tryNativeScreenshot 尝试原生抓屏。
//
// 返回 (shot, true, nil) 表示成功；(_, false, nil) 表示应回退脚本路径（后端或设备没有原生通道）；
// 其它情况是真实失败，必须原样上报——尤其不能在 result_unknown 之后偷偷重跑脚本。
// region 为空时按 maxWidth 整屏缩放；region 非空时按截图坐标裁剪再按 scale 缩放，两者互斥。
func (c *Core) tryNativeScreenshot(ctx context.Context, sessionID string, maxWidth int, format string,
	region []int, scale float64, modelCapture, marks bool) (nativeCapture, bool, error) {
	arguments := map[string]any{
		"format": format,
		// 图片必须落盘：MCP 侧通过既有的 download_file 通路取文件，原生信封里不带像素。
		"save": true,
	}
	if modelCapture {
		arguments["model"] = true
	}
	if marks {
		arguments["marks"] = true
	}
	if len(region) > 0 {
		arguments["region"] = region
		arguments["scale"] = scale
		if modelCapture {
			arguments["max_width"] = maxWidth
		}
	} else {
		arguments["max_width"] = maxWidth
	}

	raw, err := c.invokeNative(ctx, sessionID, nativeScreenshotOperation, arguments, nativeScreenshotTimeoutSeconds)
	if err != nil {
		if isUnsupportedNative(err) {
			return nativeCapture{}, false, nil
		}
		return nativeCapture{}, false, err
	}
	var shot nativeCapture
	if err := json.Unmarshal(raw, &shot); err != nil {
		return nativeCapture{}, false, &Error{Code: "SCREENSHOT_FAILED", Message: "device returned an unreadable native screenshot result"}
	}
	// id 由客户端生成，MCP 侧只做形状校验：绝不静默替换成自己的 id，
	// 否则后续 click 携带的 screenshot_id 会和设备侧记录分叉。
	if !validScreenshotID(shot.ScreenshotID) {
		return nativeCapture{}, false, &Error{
			Code:    "SCREENSHOT_FAILED",
			Message: "device returned an invalid screenshot_id",
			Hint:    "客户端与 MCP 的版本可能不匹配；升级到同一发布批次后重试",
		}
	}
	if shot.Path == "" || shot.Geometry.Width <= 0 || shot.Geometry.Height <= 0 ||
		shot.Geometry.ScreenWidth <= 0 || shot.Geometry.ScreenHeight <= 0 {
		return nativeCapture{}, false, &Error{Code: "SCREENSHOT_FAILED", Message: "device returned an unexpected native screenshot result"}
	}
	return shot, true, nil
}

// screenshot 是模型可见的统一截图入口：固定 1280 长边、可选 ROI 和 UIA Set-of-Marks。
// 旧 take_screenshot 保持原有 max_width / scale 契约；此工具只走原生通道。
func (c *Core) screenshot(ctx context.Context, raw json.RawMessage) (any, []Image, error) {
	var input struct {
		SessionID string `json:"session_id"`
		Region    []int  `json:"region"`
		Marks     *bool  `json:"marks"`
	}
	if err := decodeArguments(raw, &input); err != nil {
		return nil, nil, err
	}
	latest, ok := c.desktop.latest(input.SessionID)
	if err := validateCaptureRegion(0, input.Region, latest.Geometry, ok); err != nil {
		return nil, nil, err
	}
	marks := true
	if input.Marks != nil {
		marks = *input.Marks
	}
	// marks=false 且未要求 region 时，直接使用平台推送缓存里的最新帧：
	// 不再让设备抓屏/落盘/分块下载；旧平台/旧设备/暂无帧会回退到下面的原生抓屏。
	if !marks && len(input.Region) == 0 {
		result, images, fallback, err := c.tryPushedScreenshot(ctx, input.SessionID)
		if err != nil {
			return nil, nil, err
		}
		if !fallback {
			return result, images, nil
		}
	}
	shot, ok, err := c.tryNativeScreenshot(ctx, input.SessionID, modelScreenshotMaxWidth,
		"png", input.Region, 1.0, true, marks)
	if err != nil {
		return nil, nil, err
	}
	if !ok {
		return nil, nil, unsupportedClient(nativeScreenshotOperation,
			"该设备客户端不支持模型截图管线；请升级 Qt 客户端")
	}
	data, images, err := c.finishScreenshot(ctx, input.SessionID, shot.Path, shot.Geometry,
		shot.ScreenshotID, shot.Format, "native")
	if err != nil {
		return nil, nil, err
	}
	result, _ := data.(map[string]any)
	if result != nil {
		result["model_capture"] = true
		result["max_long_edge"] = modelScreenshotMaxWidth
		result["marks"] = shot.Marks
		result["marked_count"] = shot.MarkedCount
		result["uia_available"] = shot.UIAAvailable
		result["mark_source"] = shot.MarkSource
		if !marks {
			result["mark_source"] = "none"
		} else if len(shot.MarksList) > 0 {
			c.desktop.setMarks(input.SessionID, shot.ScreenshotID, shot.MarksList)
			result["marks_list"] = shot.MarksList
			result["marks_compact"] = formatCompactMarks(shot.MarksList)
			result["hint"] = fmt.Sprintf("click with screenshot_id=%s and mark=N (or x,y coordinates)", shot.ScreenshotID)
		}
	}
	return result, images, nil
}

// downloadScreenshot 只取回图像，不改变桌面坐标基准；窗口图和桌面图共用传输路径。
func (c *Core) downloadScreenshot(ctx context.Context, sessionID, devicePath string) ([]byte, error) {
	var imageData []byte
	if downloader, ok := c.backend.(BinaryDownloader); ok {
		data, err := downloader.DownloadBytes(ctx, sessionID, devicePath)
		if err != nil {
			return nil, err
		}
		imageData = data
	} else {
		downloaded, err := c.backend.Invoke(ctx, Request{Name: DownloadFile, Input: mustJSON(map[string]any{
			"session_id": sessionID, "remote_path": devicePath,
		})})
		if err != nil {
			return nil, err
		}
		var file struct {
			LocalPath string `json:"local_path"`
		}
		if err := decodeResult(downloaded, &file); err != nil || file.LocalPath == "" {
			return nil, &Error{Code: "SCREENSHOT_FAILED", Message: "screenshot download returned no local file"}
		}
		data, readErr := os.ReadFile(file.LocalPath)
		_ = os.Remove(file.LocalPath)
		if readErr != nil {
			return nil, &Error{Code: "SCREENSHOT_FAILED", Message: "could not read the downloaded screenshot"}
		}
		imageData = data
	}
	if len(imageData) == 0 {
		return nil, &Error{Code: "SCREENSHOT_FAILED", Message: "device returned an empty screenshot"}
	}

	return imageData, nil
}

// finishScreenshot 下载设备上的临时截图、读入内存、登记坐标基准并返回工具结果。
//
// 两条路径（原生 / 脚本）只有"谁生成 id、谁管临时文件"不同：
// 原生路径的临时文件由客户端按会话回收（最多保留 5 张，会话结束全删）。
func (c *Core) finishScreenshot(ctx context.Context, sessionID, devicePath string, geometry screenGeometry,
	providedID, format, source string) (any, []Image, error) {
	if source == "native" && devicePath != "" {
		// 图片要么已经读进内存、要么下载失败；两种情况设备都不需要再留着这份临时文件。
		// release 是纯清理：不能让它的一次平台往返阻塞截图结果，后台限流执行。
		defer c.releaseNativeScreenshotAsync(sessionID, devicePath)
	}

	imageData, err := c.downloadScreenshot(ctx, sessionID, devicePath)
	if err != nil {
		return nil, nil, err
	}

	screenshotID := providedID
	if screenshotID == "" {
		screenshotID = c.desktop.newScreenshotID(sessionID)
	}
	c.desktop.remember(sessionID, screenshotRef{ID: screenshotID, Geometry: geometry})

	mimeType := "image/png"
	if strings.EqualFold(format, "jpeg") || strings.EqualFold(format, "jpg") {
		mimeType = "image/jpeg"
	}
	result := map[string]any{
		"screenshot_id": screenshotID,
		"session_id":    sessionID,
		"width":         geometry.Width,
		"height":        geometry.Height,
		"screen_left":   geometry.Left,
		"screen_top":    geometry.Top,
		"screen_width":  geometry.ScreenWidth,
		"screen_height": geometry.ScreenHeight,
		"format":        format,
		"size_bytes":    len(imageData),
		// capture_source 说明这一张是设备原生抓屏还是旧脚本抓屏，便于排查版本混用。
		"capture_source": source,
	}
	geometry.annotateCoordinates(result)
	return result, []Image{{MIMEType: mimeType, Data: imageData}}, nil
}

// 后台截图清理的并发上限：正常截图不会排队；积压时宁可让设备按会话上限回收，
// 也不为了一次清理把工具结果拖住。
const maxAsyncScreenshotReleases = 4

var (
	screenshotReleaseSlots = make(chan struct{}, maxAsyncScreenshotReleases)
	// screenshotReleaseWait 只给测试用：等后台 release 收敛后再断言副作用。
	screenshotReleaseWait sync.WaitGroup
)

// releaseNativeScreenshotAsync 在后台回收设备上的临时截图。
//
// 截图的像素已经在工具结果里，release 只是磁盘清理；把它从关键路径拿掉，
// 省掉一次平台往返。队列满时直接放弃：客户端每个会话最多保留 5 张，
// 会话结束会统一删除，不会无界增长。
func (c *Core) releaseNativeScreenshotAsync(sessionID, path string) {
	if path == "" || c.backend == nil {
		return
	}
	select {
	case screenshotReleaseSlots <- struct{}{}:
	default:
		return
	}
	screenshotReleaseWait.Add(1)
	go func() {
		defer screenshotReleaseWait.Done()
		defer func() { <-screenshotReleaseSlots }()
		c.releaseNativeScreenshot(context.Background(), sessionID, path)
	}()
}

// releaseNativeScreenshot 尽力让设备删除临时截图。
//
// 用去掉取消的 context：工具本身被取消时，清理仍然应该发生（但只等几秒）。
// 旧客户端没有 screen.release 能力时这里会拿到 UNSUPPORTED_CLIENT，静默忽略即可。
func (c *Core) releaseNativeScreenshot(ctx context.Context, sessionID, path string) {
	if path == "" {
		return
	}
	cleanupCtx, cancel := context.WithTimeout(context.WithoutCancel(ctx), nativeReleaseTimeoutSeconds+time.Second)
	defer cancel()
	_, _ = c.invokeNative(cleanupCtx, sessionID, nativeScreenshotReleaseOperation,
		map[string]any{"path": path}, nativeReleaseTimeoutSeconds)
}

// validateCaptureRegion 校验 take_screenshot 的 region/scale 组合（纯函数，便于单测钉住错误分支）。
//
// latest 是最近一张截图的几何；hasLatest 表示该会话是否已有快照。region 为截图坐标
// [left,top,right,bottom]（右下开区间）。返回 nil 表示合法，否则是可直接上报的业务错误。
func validateCaptureRegion(maxWidth int, region []int, latest screenGeometry, hasLatest bool) error {
	if len(region) == 0 {
		return nil
	}
	if maxWidth != 0 {
		return &Error{Code: "INVALID_ARGUMENT", Message: "region and max_width are mutually exclusive"}
	}
	if len(region) != 4 {
		return &Error{Code: "INVALID_ARGUMENT", Message: "region must be [left,top,right,bottom]"}
	}
	if region[2] <= region[0] || region[3] <= region[1] {
		return &Error{Code: "INVALID_ARGUMENT", Message: "region must have a positive area"}
	}
	if region[0] < 0 || region[1] < 0 {
		return &Error{Code: "INVALID_ARGUMENT", Message: "region must not be negative"}
	}
	if !hasLatest {
		return &Error{Code: "SCREENSHOT_REQUIRED", Message: "call take_screenshot for this session first; region coordinates are pixels in the latest screenshot"}
	}
	if region[2] > latest.Width || region[3] > latest.Height {
		return &Error{Code: "INVALID_ARGUMENT", Message: fmt.Sprintf(
			"region must be inside the latest screenshot (%dx%d)", latest.Width, latest.Height)}
	}
	return nil
}

// requireFreshScreenshot 校验调用方声明的坐标基准；省略 id 时沿用最新一张。
func (c *Core) requireFreshScreenshot(sessionID, id string) error {
	if id == "" {
		return nil
	}
	latest, ok := c.desktop.latest(sessionID)
	if !ok {
		return &Error{Code: "SCREENSHOT_REQUIRED", Message: "call take_screenshot for this session first; coordinates are pixels in the latest screenshot"}
	}
	if latest.ID == id {
		return nil
	}
	if _, age, known := c.desktop.find(sessionID, id); known {
		return &Error{Code: "STALE_SCREENSHOT", Message: fmt.Sprintf(
			"screenshot_id %s is stale: %d newer screenshot(s) exist and the latest is %s. Re-run take_screenshot and use the new coordinates.",
			id, age, latest.ID)}
	}
	return &Error{Code: "STALE_SCREENSHOT", Message: fmt.Sprintf(
		"screenshot_id %s is unknown; the latest screenshot is %s. Re-run take_screenshot.", id, latest.ID)}
}
