package core

import (
	"encoding/json"
	"strings"
	"time"

	"agentremote/internal/platform/audit"
	"agentremote/internal/platform/protocol"
	"agentremote/internal/platform/session"
	"agentremote/internal/platform/task"
)

// 原生操作：与 execute_command 共用授权、任务、幂等与取消，但不接受脚本文本。
//
// 白名单是唯一入口：operation 只能是下面这些名字之一，参数是结构化 JSON。
// 客户端（Qt）对同一份名单再校验一次，平台侧校验不能省：被攻破的设备连接
// 不能靠“我已经校验过”绕过平台。
var nativeOperations = map[string]struct{}{
	"screen.capture":       {}, // 抓屏并存快照，返回截图几何
	"screen.release":       {}, // 删除设备上的临时截图（MCP 取走图片后回收）
	"input.click":          {}, // 坐标点击 + 可选变化检测
	"input.move":           {}, // 移动鼠标（含平滑移动）
	"input.drag":           {}, // 拖动
	"input.keys":           {}, // 原生按键（VK 码数组 + repeat/interval）
	"input.type":           {}, // 原生文本输入（type / paste）
	"vision.find":          {}, // 文字 / 图像定位
	"vision.click_target":  {}, // 定位 + 点击（客户端内原子执行）
	"vision.save_template": {}, // 从最近快照裁剪模板
	"vision.find_image":    {}, // 按模板名称匹配（多尺度）
	"window.list":          {}, // 枚举顶层窗口
	"window.at":            {}, // 截图坐标查窗口
	"window.steps":         {}, // 有界同窗口 UIA 步骤
	"window.manage":        {}, // 指定窗口的状态或几何变更
	"window.capture":       {}, // 指定窗口 PNG + 同一组控件编号
	"window.scroll":        {}, // 按控件快照定向滚动
	"window.inspect":       {}, // 窗口元素树快照（inspect_window）
	"window.act":           {}, // 对窗口元素执行动作（act_on_element）
	"browser.open":         {}, // 打开或连接受控 Chrome/Edge/CDP
	"browser.targets":      {}, // 列出浏览器 CDP 目标
	"browser.snapshot":     {}, // 浏览器 Accessibility 语义快照
	"browser.act":          {}, // 浏览器元素动作或导航
	"vision.wait_change":   {}, // 通用像素变化等待
	"vision.wait_stable":   {}, // 通用像素稳定等待
	"vision.read_color":    {}, // 单像素颜色读取
	"vision.read_progress": {}, // 进度条填充读取
}

// 原生操作的超时：默认 10 秒、上限 25 秒，都要小于单次工具调用 30 秒预算。
const (
	defaultNativeTimeoutSeconds = 10
	maxNativeTimeoutSeconds     = 25
)

// supportsOperation 判断设备是否声明了某个原生能力。
//
// 能力是设备自报的，平台只做“是否声明”的判断；真正的授权仍由会话决定，
// 能力缺失只影响可用性，不能用来放宽权限。
func supportsOperation(capabilities []string, operation string) bool {
	for _, capability := range capabilities {
		if capability == operation {
			return true
		}
	}
	return false
}

// sanitizeCapabilities 校验设备自报的能力集合：去空白、去重、限制长度与数量。
//
// 不认识的字符串不报错也不保留语义——平台只把它当作“客户端说它支持”。
// 未知名字忽略掉，避免客户端升级后旧平台因为不认识的条目拒绝注册。
func sanitizeCapabilities(raw []string) ([]string, error) {
	if len(raw) == 0 {
		return nil, nil
	}
	if len(raw) > protocol.MaxCapabilitiesPerDevice {
		return nil, newProtocolError("INVALID_ARGUMENT", "too many capabilities")
	}
	seen := make(map[string]struct{}, len(raw))
	cleaned := make([]string, 0, len(raw))
	for _, value := range raw {
		name := strings.TrimSpace(value)
		if name == "" {
			continue
		}
		if len(name) > protocol.MaxCapabilityLen {
			return nil, newProtocolError("INVALID_ARGUMENT", "capability name is too long")
		}
		if _, duplicate := seen[name]; duplicate {
			continue
		}
		if _, known := nativeOperations[name]; !known && name != protocol.CapabilityScreenPush {
			continue
		}
		seen[name] = struct{}{}
		cleaned = append(cleaned, name)
	}
	return cleaned, nil
}

// supportsCapability 判断设备是否声明了某个非操作类能力（例如 screen.push）。
func supportsCapability(capabilities []string, capability string) bool {
	for _, value := range capabilities {
		if value == capability {
			return true
		}
	}
	return false
}

// handleExecuteNative 处理一条原生操作请求。
//
// 与 handleExecuteCommand 的差别只在“载荷是白名单操作 + JSON”：
// 会话授权、设备在线、任务限额、request_id 幂等、取消与终态语义全部复用。
func (s *Service) handleExecuteNative(caller *Caller, message protocol.Message) error {
	if err := s.requireIDs("session_id", message.SessionID, "request_id", message.RequestID); err != nil {
		return err
	}
	operation := strings.TrimSpace(message.Operation)
	if operation == "" || len(operation) > protocol.MaxNativeOperationLen {
		return newProtocolError("INVALID_ARGUMENT", "operation is required and bounded")
	}
	if _, known := nativeOperations[operation]; !known {
		return newProtocolError("UNSUPPORTED_OPERATION", "operation is not in the native whitelist")
	}
	arguments := message.Arguments
	if len(arguments) == 0 {
		arguments = json.RawMessage(`{}`)
	}
	if len(arguments) > s.config.NativeArgumentMaxBytes {
		return newProtocolError("INVALID_ARGUMENT", "arguments exceed native_argument_max_bytes")
	}
	if !json.Valid(arguments) {
		return newProtocolError("INVALID_ARGUMENT", "arguments must be valid JSON")
	}
	timeoutSeconds := message.TimeoutSeconds
	if timeoutSeconds <= 0 {
		timeoutSeconds = defaultNativeTimeoutSeconds
	}
	if timeoutSeconds < 1 || timeoutSeconds > maxNativeTimeoutSeconds {
		return newProtocolError("INVALID_ARGUMENT", "timeout_seconds must be between 1 and 25")
	}

	// 授权与命令完全一致：已批准/活跃会话、同一操作者连接、会话仍有余期。
	sessionRecord, err := s.authorizeForDevice(caller, message.SessionID)
	if err != nil {
		return err
	}
	deviceInfo, ok := s.devices.Get(sessionRecord.DeviceID)
	if !ok {
		return newProtocolError("DEVICE_OFFLINE", "device is no longer online")
	}
	if !supportsOperation(deviceInfo.Capabilities, operation) {
		// 明确区分“客户端太旧”与“操作不存在”，让 Agent 知道该升级还是该改参数。
		return newProtocolError("UNSUPPORTED_CLIENT",
			"device does not advertise capability "+operation+"; ask the owner to upgrade the client")
	}

	return s.submitTask(caller, taskSubmission{
		message: message,
		session: sessionRecord,
		frame: func(requestID string) protocol.Message {
			return protocol.Message{
				Type:           protocol.TypeExecuteNative,
				SessionID:      sessionRecord.ID,
				RequestID:      requestID,
				Operation:      operation,
				Arguments:      arguments,
				TimeoutSeconds: timeoutSeconds,
			}
		},
		timeout:     time.Duration(timeoutSeconds) * time.Second,
		auditEvent:  "native_submitted",
		auditDetail: []any{"operation", operation},
		deliverErr:  "could not deliver operation to device",
	})
}

// taskSubmission 描述一次“提交给设备执行的任务”。
//
// 命令与原生操作共用同一套：任务限额与幂等 → 会话激活 → 投递 → 回执。
// 差异只在帧内容、超时上限、审计事件与投递失败文案。
type taskSubmission struct {
	message     protocol.Message // 原始请求帧：用于回执的 correlation_id 与 request_id
	session     *session.Session
	frame       func(requestID string) protocol.Message
	timeout     time.Duration
	auditEvent  string
	auditDetail []any
	deliverErr  string
}

const maxQueuedTasksPerSession = 64

type queuedTask struct {
	caller     *Caller
	submission taskSubmission
	deadline   time.Time
}

type expiredQueuedTask struct {
	sessionID string
	requestID string
}

func (s *Service) enqueueTask(sessionID string, item queuedTask) (created bool, ok bool) {
	s.taskQueueMu.Lock()
	defer s.taskQueueMu.Unlock()
	queue := s.taskQueue[sessionID]
	for _, existing := range queue {
		if existing.submission.message.RequestID == item.submission.message.RequestID {
			return false, true
		}
	}
	if len(queue) >= maxQueuedTasksPerSession {
		return false, false
	}
	if item.deadline.IsZero() && item.submission.timeout > 0 {
		item.deadline = time.Now().Add(item.submission.timeout)
	}
	s.taskQueue[sessionID] = append(queue, item)
	return true, true
}

func (s *Service) expireQueuedTasks(now time.Time) []expiredQueuedTask {
	s.taskQueueMu.Lock()
	defer s.taskQueueMu.Unlock()
	var expired []expiredQueuedTask
	for sessionID, queue := range s.taskQueue {
		kept := queue[:0]
		for _, item := range queue {
			if !item.deadline.IsZero() && !now.Before(item.deadline) {
				expired = append(expired, expiredQueuedTask{
					sessionID: sessionID,
					requestID: item.submission.message.RequestID,
				})
				continue
			}
			kept = append(kept, item)
		}
		if len(kept) == 0 {
			delete(s.taskQueue, sessionID)
		} else {
			s.taskQueue[sessionID] = kept
		}
	}
	return expired
}

func (s *Service) cancelQueuedTask(sessionID, requestID string) bool {
	s.taskQueueMu.Lock()
	defer s.taskQueueMu.Unlock()
	queue := s.taskQueue[sessionID]
	for i, item := range queue {
		if item.submission.message.RequestID == requestID {
			s.taskQueue[sessionID] = append(queue[:i], queue[i+1:]...)
			if len(s.taskQueue[sessionID]) == 0 {
				delete(s.taskQueue, sessionID)
			}
			return true
		}
	}
	return false
}

func (s *Service) clearTaskQueue(sessionID string) {
	s.taskQueueMu.Lock()
	defer s.taskQueueMu.Unlock()
	delete(s.taskQueue, sessionID)
}

func (s *Service) hasQueuedTask(sessionID, requestID string) bool {
	s.taskQueueMu.Lock()
	defer s.taskQueueMu.Unlock()
	for _, item := range s.taskQueue[sessionID] {
		if item.submission.message.RequestID == requestID {
			return true
		}
	}
	return false
}

func (s *Service) drainTaskQueue(sessionID string) {
	for {
		s.taskQueueMu.Lock()
		queue := s.taskQueue[sessionID]
		if len(queue) == 0 {
			s.taskQueueMu.Unlock()
			return
		}
		item := queue[0]
		s.taskQueueMu.Unlock()

		sessionRecord, ok := s.sessions.Get(sessionID)
		if !ok || (sessionRecord.Status != session.StatusApproved && sessionRecord.Status != session.StatusActive) {
			s.clearTaskQueue(sessionID)
			return
		}
		// 排队等待期间已超过自身截止时间的任务不再派发，避免迟到的点击/命令误伤当前界面。
		if !item.deadline.IsZero() && !time.Now().Before(item.deadline) {
			s.cancelQueuedTask(sessionID, item.submission.message.RequestID)
			s.send(sessionRecord.OperatorConnectionID, protocol.Message{
				Type:        protocol.TypeCommandResult,
				SessionID:   sessionID,
				RequestID:   item.submission.message.RequestID,
				Status:      string(task.StatusTimedOut),
				ResultKnown: true,
			})
			s.audit.Event("command_queue_timed_out", "session", audit.RedactID(sessionID), "request", audit.RedactID(item.submission.message.RequestID))
			continue
		}
		taskRecord, created, err := s.tasks.Start(sessionID, item.submission.message.RequestID, item.submission.timeout)
		if err != nil {
			if err == task.ErrTaskLimit {
				return
			}
			s.cancelQueuedTask(sessionID, item.submission.message.RequestID)
			continue
		}
		s.cancelQueuedTask(sessionID, item.submission.message.RequestID)
		if !created {
			continue
		}
		if _, err := s.sessions.Activate(sessionID, item.caller.ConnectionID); err != nil {
			s.tasks.Finish(sessionID, item.submission.message.RequestID, task.StatusResultUnknown, nil, false)
			continue
		}
		if !s.send(sessionRecord.DeviceConnectionID, item.submission.frame(taskRecord.RequestID)) {
			s.tasks.Finish(sessionID, item.submission.message.RequestID, task.StatusResultUnknown, nil, false)
			s.send(sessionRecord.OperatorConnectionID, protocol.Message{
				Type:        protocol.TypeCommandResult,
				SessionID:   sessionID,
				RequestID:   taskRecord.RequestID,
				Status:      string(task.StatusResultUnknown),
				ResultKnown: false,
			})
			continue
		}
		detail := append([]any{"session", audit.RedactID(sessionID),
			"request", audit.RedactID(taskRecord.RequestID),
			"device", audit.RedactID(sessionRecord.DeviceID),
			"dequeued", true}, item.submission.auditDetail...)
		s.audit.Event(item.submission.auditEvent, detail...)
	}
}

// submitTask 是命令与原生操作唯一的提交入口。
//
// 幂等语义与原来的 handleExecuteCommand 完全一致：
// 同一会话内重复的 request_id 返回原任务状态而不重复执行；
// 并发达到 max_tasks_per_session 时不直接拒绝，而是进入会话 FIFO 队列等待空位；
// 投递失败一律把任务收敛成 result_unknown（可能已生效），不当作失败。
func (s *Service) submitTask(caller *Caller, submission taskSubmission) error {
	if s.hasQueuedTask(submission.session.ID, submission.message.RequestID) {
		return s.sendResponse(caller, submission.message, protocol.Message{
			Type:      protocol.TypeCommandAccepted,
			SessionID: submission.session.ID,
			RequestID: submission.message.RequestID,
			Status:    string(task.StatusQueued),
		})
	}
	taskRecord, created, err := s.tasks.Start(submission.session.ID, submission.message.RequestID, submission.timeout)
	if err == task.ErrTaskLimit {
		enqueued, ok := s.enqueueTask(submission.session.ID, queuedTask{caller: caller, submission: submission})
		if !ok {
			return s.taskProtocolError(err)
		}
		if enqueued {
			s.audit.Event(submission.auditEvent+"_queued",
				append([]any{"session", audit.RedactID(submission.session.ID),
					"request", audit.RedactID(submission.message.RequestID),
					"device", audit.RedactID(submission.session.DeviceID)}, submission.auditDetail...)...)
		}
		return s.sendResponse(caller, submission.message, protocol.Message{
			Type:      protocol.TypeCommandAccepted,
			SessionID: submission.session.ID,
			RequestID: submission.message.RequestID,
			Status:    string(task.StatusQueued),
		})
	}
	if err != nil {
		return s.taskProtocolError(err)
	}
	if !created {
		return s.sendResponse(caller, submission.message, protocol.Message{
			Type:      protocol.TypeCommandAccepted,
			SessionID: submission.session.ID,
			RequestID: taskRecord.RequestID,
			Status:    string(taskRecord.Status),
		})
	}
	if _, err := s.sessions.Activate(submission.session.ID, caller.ConnectionID); err != nil {
		s.tasks.Finish(submission.session.ID, submission.message.RequestID, task.StatusResultUnknown, nil, false)
		return s.sessionProtocolError(err)
	}
	if !s.send(submission.session.DeviceConnectionID, submission.frame(taskRecord.RequestID)) {
		s.tasks.Finish(submission.session.ID, submission.message.RequestID, task.StatusResultUnknown, nil, false)
		return newProtocolError("DEVICE_UNAVAILABLE", submission.deliverErr)
	}
	detail := append([]any{"session", audit.RedactID(submission.session.ID),
		"request", audit.RedactID(taskRecord.RequestID),
		"device", audit.RedactID(submission.session.DeviceID)}, submission.auditDetail...)
	s.audit.Event(submission.auditEvent, detail...)
	return s.sendResponse(caller, submission.message, protocol.Message{
		Type:      protocol.TypeCommandAccepted,
		SessionID: submission.session.ID,
		RequestID: taskRecord.RequestID,
		Status:    string(taskRecord.Status),
	})
}
