//通过 WebSocket 传输的版本化 JSON 消息

package protocol

import (
	"encoding/json"
	"errors"
	"fmt"
)

// 协议版本
const Version = 1

// 业务类型是明确的，因此未来的业务永远不能与代理辅助流量共享会话、权限集或频道。
const (
	BusinessAgentAssist = "agent_assist"
)

// 信息类型
const (
	TypeAuthenticateOperator = "authenticate_player" //连接平台
	TypeAuthenticated        = "authenticated"

	TypeRegisterDevice           = "register_device"
	TypeDeviceRegistered         = "device_registered"
	TypeDeviceHeartbeat          = "device_heartbeat"
	TypeHeartbeatAck             = "heartbeat_ack"
	TypeUpdateTemporaryPassword  = "update_temporary_password"
	TypeTemporaryPasswordUpdated = "temporary_password_updated"

	TypeRequestSession     = "request_session"
	TypeSessionRequest     = "session_request"
	TypeSessionCreated     = "session_created"
	TypeSessionStatus      = "session_status"
	TypeApproveSession     = "approve_session"
	TypeRejectSession      = "reject_session"
	TypeOpenSessionChannel = "open_session_channel"
	TypeCloseSession       = "close_session"

	TypeExecuteCommand = "execute_command"
	// 原生操作帧：与 execute_command 共用任务、幂等与取消机制，
	// 但不接受脚本文本，operation 必须是平台白名单里的名字。
	TypeExecuteNative    = "execute_native"
	TypeCommandAccepted  = "command_accepted"
	TypeCommandOutput    = "command_output"
	TypeCommandResult    = "command_result"
	TypeGetCommandResult = "get_command_result"
	TypeCancelCommand    = "cancel_command"
	TypeCommandCanceled  = "command_cancelled"

	TypeDownloadFile       = "download_file"
	TypeCancelFileDownload = "cancel_file_download"
	TypeFileChunk          = "file_chunk"
	TypeFileDownloadResult = "file_download_result"

	TypeUploadFile       = "upload_file"
	TypeCancelFileUpload = "cancel_file_upload"
	TypeFileUploadChunk  = "file_upload_chunk"
	TypeFileUploadResult = "file_upload_result"

	TypeAskUser              = "ask_user"
	TypeUserQuestionAccepted = "user_question_accepted"
	TypeGetUserReply         = "get_user_reply"
	TypeUserReply            = "user_reply"
	TypeUserQuestionFailed   = "user_question_failed"
	TypeCancelUserQuestion   = "cancel_user_question"

	TypeListDevices     = "list_devices"
	TypeDeviceList      = "device_list"
	TypeListSessions    = "list_sessions"
	TypeSessionList     = "session_list"
	TypeTakeoverSession = "takeover_session"
	TypeCloseMySessions = "close_my_sessions"

	// 客户端主动推流截图：设备 -> 平台分块帧，操作者从平台内存取图。
	TypeScreenFrameBegin       = "screen_frame_begin"
	TypeScreenFrameChunk       = "screen_frame_chunk"
	TypeScreenFrameUnchanged   = "screen_frame_unchanged"
	TypeScreenPushHint         = "screen_push_hint"
	TypeScreenFrameRejected    = "screen_frame_rejected"
	TypeGetPushedScreenshot    = "get_pushed_screenshot"
	TypePushedScreenshot       = "pushed_screenshot"
	TypeFetchPushedScreenshot  = "fetch_pushed_screenshot"
	TypePushedScreenshotChunk  = "pushed_screenshot_chunk"
	TypePushedScreenshotResult = "pushed_screenshot_result"

	TypePing  = "ping"
	TypePong  = "pong"
	TypeError = "error"
)

// 连接状态值，它们在 internal/platform/session 中被镜像。
const (
	StatusRequested       = "requested"
	StatusPendingApproval = "pending_approval"
	StatusApproved        = "approved"
	StatusActive          = "active"
	StatusClosed          = "closed"
	StatusRejected        = "rejected"
	StatusExpired         = "expired"
	StatusInterrupted     = "interrupted"
)

// 任务状态值，它们在 internal/platform/task 中被镜像。
const (
	TaskQueued        = "queued"
	TaskRunning       = "running"
	TaskSucceeded     = "succeeded"
	TaskFailed        = "failed"
	TaskTimedOut      = "timed_out"
	TaskCancelled     = "cancelled"
	TaskResultUnknown = "result_unknown"
)

// 默认最大消息体字节数
const DefaultMaxMessageBytes = 256 << 10

// 原生操作的输入边界。operation 名字要短，capabilities 是设备自报的短名单；
// arguments 的上限由配置 max_frame_bytes 与 native_argument_max_bytes 共同约束。
const (
	MaxNativeOperationLen    = 64
	MaxCapabilityLen         = 64
	MaxCapabilitiesPerDevice = 32
)

// 设备/平台能力名。设备在 register_device 的 capabilities 中上报 screen.push；
// 平台在 authenticated / device_registered 响应的 server_capabilities 中声明。
const (
	CapabilityScreenPush = "screen.push"
)

// ServerCapabilities 返回当前平台支持的能力列表。旧客户端忽略该字段，
// 新客户端据此判断是否启动截图推流。
func ServerCapabilities() []string {
	return []string{CapabilityScreenPush}
}

var ErrMessageTooLarge = errors.New("protocol message exceeds configured maximum")

// Message 是每个平台消息的通用信封。字段仅在需要它们的消息类型中填充。密码字段仅在身份验证/设备注册消息中有效，且从不记录。
//
// 所有帧字段靠 Type 判别，属于“按需填充的联合体”：下面每组前的空行就是一种分组，
// 某类帧只应携带自己那一组。新增字段请放到对应组里，不要随手追加到末尾。
type Message struct {
	// 信封：所有帧共有。
	Version      int    `json:"version"`
	BusinessType string `json:"business_type,omitempty"`
	Type         string `json:"type"`
	RequestID    string `json:"request_id,omitempty"`
	// CorrelationID echoes a caller-generated value on the direct response to
	// a request. Asynchronous events leave it empty.
	CorrelationID string `json:"correlation_id,omitempty"`
	ConnectionID  string `json:"connection_id,omitempty"`
	DeviceID      string `json:"device_id,omitempty"`
	SessionID     string `json:"session_id,omitempty"`
	Sequence      uint64 `json:"sequence,omitempty"`

	// 认证：操作者用 player_password 换中继使用权，不授予任何设备权限。
	// 线上字段名是历史包袱（早期把操作者叫 player），值不能改，代码里统一叫 operator。
	IdentityType     string `json:"identity_type,omitempty"`
	OperatorPassword string `json:"player_password,omitempty"`
	OperatorIdentity string `json:"operator_identity,omitempty"`

	// 设备注册与临时密码：device_name/platform 只在注册时上报；
	// temporary_password 是所有权凭据（服务端只存盐+哈希，不进日志）。
	DeviceName        string `json:"device_name,omitempty"`
	Platform          string `json:"platform,omitempty"`
	TemporaryPassword string `json:"temporary_password,omitempty"`
	PasswordVersion   int    `json:"password_version,omitempty"`
	ExpiresAt         int64  `json:"expires_at,omitempty"`

	// 会话：purpose 必填且会显示在设备端的审批弹窗里。
	// permissions 保留给旧客户端；当前批准即全权，MCP 侧不再暴露该参数。
	Purpose     string   `json:"purpose,omitempty"`
	Permissions []string `json:"permissions,omitempty"`

	// 设备所有者询问：answer/answer_source/selected_index 只出现在结果帧里。
	// 只有 answered 带有效答案；cancelled / timed_out / result_unknown 都不等于用户同意。
	Question      string   `json:"question,omitempty"`
	Options       []string `json:"options,omitempty"`
	Answer        string   `json:"answer,omitempty"`
	AnswerSource  string   `json:"answer_source,omitempty"`
	SelectedIndex *int     `json:"selected_index,omitempty"`

	// 原生操作：operation 是白名单名字，arguments 是有界 JSON（默认 ≤128 KiB）。
	// client_version / capabilities 只在设备注册与设备快照里出现，不出现在命令帧里。
	Operation     string          `json:"operation,omitempty"`
	Arguments     json.RawMessage `json:"arguments,omitempty"`
	ClientVersion string          `json:"client_version,omitempty"`
	Capabilities  []string        `json:"capabilities,omitempty"`

	// 命令：cursor 用于分页拉取输出，必须单调递增。
	Command          string `json:"command,omitempty"`
	WorkingDirectory string `json:"working_directory,omitempty"`
	TimeoutSeconds   int    `json:"timeout_seconds,omitempty"`
	Cursor           int    `json:"cursor,omitempty"`

	// 文件传输：分块走 Data + Sequence，结束帧带 file_size/file_sha256 供校验。
	RemotePath string `json:"remote_path,omitempty"`
	FileName   string `json:"file_name,omitempty"`
	FileSize   int64  `json:"file_size,omitempty"`
	FileSHA256 string `json:"file_sha256,omitempty"`
	// 允许上传文件覆盖现有的远程文件。设备不直接替换文件，需要告知明确要覆盖
	Overwrite bool `json:"overwrite,omitempty"`

	// 执行输出与任务状态：result_known=false 表示“可能已经生效”，
	// 调用方不能当作失败去重试（见 core/errors.go 的三态语义）。
	Stream      string `json:"stream,omitempty"`
	Data        string `json:"data,omitempty"`
	ExitCode    *int   `json:"exit_code,omitempty"`
	Truncated   bool   `json:"truncated,omitempty"`
	ResultKnown bool   `json:"result_known,omitempty"`
	Status      string `json:"status,omitempty"`
	EOF         bool   `json:"eof,omitempty"`

	// 错误帧：code 是稳定错误码，message 给人看，不写进审计日志的正文里。
	Code    string `json:"code,omitempty"`
	Message string `json:"message,omitempty"`

	// 截图推流：设备分块推送 screen_frame_begin/chunk/unchanged，
	// 操作者从平台内存缓存查询与取图。Screenshot 承载单帧元数据。
	Screenshot     *ScreenshotFrame `json:"screenshot,omitempty"`
	FrameID        string           `json:"frame_id,omitempty"`
	AfterSequence  uint64           `json:"after_sequence,omitempty"`
	LatestSequence uint64           `json:"latest_sequence,omitempty"`
	AgeMS          int64            `json:"age_ms,omitempty"`
	Stale          bool             `json:"stale,omitempty"`
	HorizonMS      int64            `json:"horizon_ms,omitempty"`
	Reason         string           `json:"reason,omitempty"`
	CapturedAt     int64            `json:"captured_at,omitempty"`

	// 服务端能力列表：只在 authenticated / device_registered 响应中填充。
	ServerCapabilities []string `json:"server_capabilities,omitempty"`

	// 服务端时间与状态快照。
	ServerTime int64 `json:"server_time,omitempty"`

	Device   *DeviceInfo   `json:"device,omitempty"`
	Devices  []DeviceInfo  `json:"devices,omitempty"`
	Session  *SessionInfo  `json:"session,omitempty"`
	Sessions []SessionInfo `json:"sessions,omitempty"`

	// 分页结果。next_cursor 为 0 表示没有更多内容。
	Chunks      []OutputChunk `json:"chunks,omitempty"`
	NextCursor  int           `json:"next_cursor,omitempty"`
	OutputBytes int           `json:"output_bytes,omitempty"`

	ActiveSessions int `json:"active_sessions,omitempty"`
}

// ScreenshotFrame 是一张推送截图的元数据（不含像素字节）。
// 设备在 screen_frame_begin / screen_frame_unchanged 中上报，
// 平台在查询和取图结果中返回（附带 ReceivedAt / VerifiedAt / AgeMS / Stale）。
type ScreenshotFrame struct {
	FrameID      string `json:"frame_id"`
	Sequence     uint64 `json:"sequence"`
	Format       string `json:"format,omitempty"`
	Width        int    `json:"width,omitempty"`
	Height       int    `json:"height,omitempty"`
	ScreenLeft   int    `json:"screen_left,omitempty"`
	ScreenTop    int    `json:"screen_top,omitempty"`
	ScreenWidth  int    `json:"screen_width,omitempty"`
	ScreenHeight int    `json:"screen_height,omitempty"`
	Scope        string `json:"scope,omitempty"`
	SizeBytes    int64  `json:"size_bytes,omitempty"`
	SHA256       string `json:"sha256,omitempty"`
	CapturedAt   int64  `json:"captured_at,omitempty"`
	ReceivedAt   int64  `json:"received_at,omitempty"`
	VerifiedAt   int64  `json:"verified_at,omitempty"`
}

// DeviceInfo 不用加密保密
type DeviceInfo struct {
	DeviceID          string `json:"device_id"`
	Name              string `json:"name,omitempty"`
	Platform          string `json:"platform,omitempty"`
	Mode              string `json:"mode,omitempty"`
	Online            bool   `json:"online"`
	PasswordVersion   int    `json:"password_version,omitempty"`
	PasswordExpiresAt int64  `json:"password_expires_at,omitempty"`
	LastHeartbeat     int64  `json:"last_heartbeat,omitempty"`
	ActiveSessions    int    `json:"active_sessions,omitempty"`
	// 客户端自报的原生能力（如 "vision.find"）与版本号。
	// 平台只透传与校验，不假定客户端一定实现了某个能力。
	ClientVersion string   `json:"client_version,omitempty"`
	Capabilities  []string `json:"capabilities,omitempty"`
}

// SessionInfo 不用加密保密
type SessionInfo struct {
	SessionID      string   `json:"session_id"`
	DeviceID       string   `json:"device_id"`
	Operator       string   `json:"operator,omitempty"`
	OperatorDevice string   `json:"operator_device,omitempty"`
	Purpose        string   `json:"purpose,omitempty"`
	Permissions    []string `json:"permissions,omitempty"`
	Mode           string   `json:"mode,omitempty"`
	Status         string   `json:"status"`
	CreatedAt      int64    `json:"created_at,omitempty"`
	ExpiresAt      int64    `json:"expires_at,omitempty"`
	ApprovedAt     int64    `json:"approved_at,omitempty"`
	ClosedAt       int64    `json:"closed_at,omitempty"`
	CloseReason    string   `json:"close_reason,omitempty"`
}

// OutputChunk 是一个有限的 stdout/stderr 块
type OutputChunk struct {
	Stream   string `json:"stream"`
	Sequence uint64 `json:"sequence"`
	Data     string `json:"data"`
}

// Codec 验证 JSON WebSocket 消息的大小和封装字段
type Codec struct{ MaxMessageBytes int }

func NewCodec(max int) Codec {
	if max <= 0 {
		max = DefaultMaxMessageBytes
	}
	return Codec{MaxMessageBytes: max}
}

func (c Codec) Encode(m Message) ([]byte, error) {
	if m.Version == 0 {
		m.Version = Version
	}
	data, err := json.Marshal(m)
	if err != nil {
		return nil, fmt.Errorf("encode protocol message: %w", err)
	}
	if len(data) > c.maxMessageBytes() {
		return nil, fmt.Errorf("%w: %d > %d", ErrMessageTooLarge, len(data), c.maxMessageBytes())
	}
	return data, nil
}

func (c Codec) Decode(data []byte) (Message, error) {
	if len(data) == 0 {
		return Message{}, errors.New("empty protocol message")
	}
	if len(data) > c.maxMessageBytes() {
		return Message{}, fmt.Errorf("%w: %d > %d", ErrMessageTooLarge, len(data), c.maxMessageBytes())
	}
	var m Message
	if err := json.Unmarshal(data, &m); err != nil {
		return Message{}, fmt.Errorf("decode protocol message: %w", err)
	}
	if m.Version != Version {
		return Message{}, fmt.Errorf("unsupported protocol version %d", m.Version)
	}
	if m.Type == "" {
		return Message{}, errors.New("missing message type")
	}
	return m, nil
}

func (c Codec) maxMessageBytes() int {
	if c.MaxMessageBytes <= 0 {
		return DefaultMaxMessageBytes
	}
	return c.MaxMessageBytes
}

// ErrorMessage 构建一个协议错误响应
func ErrorMessage(code, message string) Message {
	return Message{Version: Version, Type: TypeError, Code: code, Message: message}
}
