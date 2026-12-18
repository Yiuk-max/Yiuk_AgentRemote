package agenttools

import (
	"strings"
)

// locateTargetInput 是 find_on_screen 与 click_target 共用的目标选择参数。
type locateTargetInput struct {
	SessionID      string  `json:"session_id"`
	Text           string  `json:"text"`
	ImagePath      string  `json:"image_path"`
	ImageB64       string  `json:"image_b64"`
	TemplateID     string  `json:"template_id"`
	Threshold      float64 `json:"threshold"`
	Match          string  `json:"match"`
	ControlType    string  `json:"control_type"`
	Region         []int   `json:"region"`
	Limit          int     `json:"limit"`
	Source         string  `json:"source"`
	TimeoutSeconds int     `json:"timeout_seconds"`
	WaitUntilFound bool    `json:"wait_until_found"`
}

// buildLocateArguments 校验「四选一」目标参数并生成原生操作的 arguments。
// 文本定位与图像/模板定位共用同一套参数结构，避免 find 与 click_target 出现两套规则。
func buildLocateArguments(input locateTargetInput) (map[string]any, error) {
	text := strings.TrimSpace(input.Text)
	imagePath := strings.TrimSpace(input.ImagePath)
	imageB64 := strings.TrimSpace(input.ImageB64)
	templateID := strings.TrimSpace(input.TemplateID)
	given := 0
	for _, value := range []string{text, imagePath, imageB64, templateID} {
		if value != "" {
			given++
		}
	}
	if given != 1 {
		return nil, &Error{Code: "INVALID_ARGUMENT",
			Message: "give exactly one of text, image_path, image_b64 or template_id"}
	}

	arguments := map[string]any{}
	switch {
	case templateID != "":
		arguments["template_id"] = templateID
	case imagePath != "":
		arguments["image_path"] = imagePath
	case imageB64 != "":
		arguments["image_b64"] = imageB64
	default:
		arguments["text"] = text
		if input.Match != "" {
			arguments["match"] = input.Match
		}
		if input.ControlType != "" {
			arguments["control_type"] = input.ControlType
		}
	}
	if imagePath != "" || imageB64 != "" || templateID != "" {
		if input.Threshold > 0 {
			arguments["threshold"] = input.Threshold
		}
	}
	if len(input.Region) > 0 {
		if len(input.Region) != 4 || input.Region[2] <= input.Region[0] || input.Region[3] <= input.Region[1] {
			return nil, &Error{Code: "INVALID_ARGUMENT",
				Message: "region must be [left,top,right,bottom] with a positive area"}
		}
		arguments["region"] = input.Region
	}
	if input.Limit > 0 {
		arguments["limit"] = input.Limit
	}
	if source := strings.TrimSpace(input.Source); source != "" {
		arguments["source"] = source
	}
	return arguments, nil
}

// locateMatch 是 find_on_screen / click_target 返回的一个候选。
type locateMatch struct {
	BBox        []int   `json:"bbox"`
	Center      []int   `json:"center"`
	Score       float64 `json:"score"`
	Source      string  `json:"source"`
	Text        string  `json:"text"`
	ControlType string  `json:"control_type"`
	// UIA 候选额外带 AutomationId 与 IsEnabled；OCR / OpenCV 候选为空/缺省。
	AutomationID string `json:"automation_id"`
	Enabled      *bool  `json:"enabled"`
}

func (m locateMatch) toMap() map[string]any {
	entry := map[string]any{
		"text":         m.Text,
		"source":       m.Source,
		"control_type": m.ControlType,
		"score":        roundScore(m.Score),
	}
	if len(m.BBox) == 4 {
		entry["bbox"] = m.BBox
	}
	if len(m.Center) == 2 {
		entry["center"] = m.Center
	}
	if m.AutomationID != "" {
		entry["automation_id"] = m.AutomationID
	}
	if m.Enabled != nil {
		entry["enabled"] = *m.Enabled
	}
	return entry
}

func locateMatchesJSON(matches []locateMatch) []map[string]any {
	result := make([]map[string]any, 0, len(matches))
	for _, match := range matches {
		result = append(result, match.toMap())
	}
	return result
}

// locateGeometry 是视觉操作返回的坐标基准几何。
type locateGeometry struct {
	ScreenshotID string `json:"screenshot_id"`
	ScreenLeft   int    `json:"screen_left"`
	ScreenTop    int    `json:"screen_top"`
	ScreenWidth  int    `json:"screen_width"`
	ScreenHeight int    `json:"screen_height"`
	Width        int    `json:"width"`
	Height       int    `json:"height"`
}

func (g locateGeometry) valid() bool {
	return g.Width > 0 && g.Height > 0 && g.ScreenWidth > 0 && g.ScreenHeight > 0
}

func (g locateGeometry) screenGeometry() screenGeometry {
	return screenGeometry{
		Left:         g.ScreenLeft,
		Top:          g.ScreenTop,
		ScreenWidth:  g.ScreenWidth,
		ScreenHeight: g.ScreenHeight,
		Width:        g.Width,
		Height:       g.Height,
	}
}

// rememberLocateGeometry 把设备回显的坐标基准登记到 Go 侧快照表：
// 未知就登记，已知就不动（find 通常复用最近一张截图，重复登记会把历史挤掉）。
func (c *Core) rememberLocateGeometry(sessionID string, g locateGeometry) screenGeometry {
	geometry := g.screenGeometry()
	if validScreenshotID(g.ScreenshotID) {
		if _, _, known := c.desktop.find(sessionID, g.ScreenshotID); !known {
			c.desktop.remember(sessionID, screenshotRef{ID: g.ScreenshotID, Geometry: geometry})
		}
	}
	return geometry
}
