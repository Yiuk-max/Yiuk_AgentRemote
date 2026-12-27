package core

import (
	"encoding/base64"
	"errors"
	"time"

	"agentremote/internal/platform/protocol"
	"agentremote/internal/platform/screenshotpush"
	"agentremote/internal/platform/session"
)

// screenshotPushError 把缓存管理器错误映射为稳定错误码与文案。
func screenshotPushError(err error) (string, string) {
	switch {
	case errors.Is(err, screenshotpush.ErrInvalidFrame):
		return "INVALID_ARGUMENT", "screenshot frame is invalid"
	case errors.Is(err, screenshotpush.ErrFrameTooLarge):
		return "FRAME_TOO_LARGE", "screenshot frame exceeds the configured size limit"
	case errors.Is(err, screenshotpush.ErrRateLimited):
		return "RATE_LIMITED", "screenshot push rate limit exceeded"
	case errors.Is(err, screenshotpush.ErrStaleSequence):
		return "FRAME_SEQUENCE_STALE", "screenshot frame sequence is not newer than the stored frame"
	case errors.Is(err, screenshotpush.ErrChunkSequence):
		return "INVALID_CHUNK_SEQUENCE", "screenshot chunk sequence is not contiguous"
	case errors.Is(err, screenshotpush.ErrChunkTooLarge):
		return "CHUNK_TOO_LARGE", "screenshot chunk exceeds the configured size"
	case errors.Is(err, screenshotpush.ErrChunkLimit):
		return "CHUNK_LIMIT", "screenshot frame exceeds the maximum chunk count"
	case errors.Is(err, screenshotpush.ErrChecksum):
		return "CHECKSUM_MISMATCH", "screenshot frame checksum does not match"
	case errors.Is(err, screenshotpush.ErrSizeMismatch):
		return "SIZE_MISMATCH", "screenshot frame size does not match"
	case errors.Is(err, screenshotpush.ErrNoFrame):
		return "NO_FRAME", "no pushed screenshot frame"
	default:
		return "INVALID_ARGUMENT", "screenshot push request failed"
	}
}

// authorizeDeviceScreenshotPush 校验设备连接是否有权向该会话推送截图：
// 只允许设备角色、自己的会话连接、已批准/活动且未过期、且具备 read_file 权限。
func (s *Service) authorizeDeviceScreenshotPush(caller *Caller, sessionID string) (*session.Session, error) {
	if caller.Role != RoleDevice {
		return nil, newProtocolError("NOT_DEVICE", "only a registered device can push screenshots")
	}
	record, err := s.deviceSession(caller, sessionID)
	if err != nil {
		return nil, err
	}
	if record.Status != session.StatusApproved && record.Status != session.StatusActive {
		return nil, newProtocolError("INVALID_SESSION_STATE", "session is not approved or active")
	}
	if !time.Now().Before(record.ExpiresAt) {
		return nil, newProtocolError("SESSION_EXPIRED", "session has expired")
	}
	if !record.HasPermission(session.PermissionReadFile) {
		return nil, newProtocolError("PERMISSION_DENIED", "session does not grant read_file permission")
	}
	info, ok := s.devices.Get(record.DeviceID)
	if !ok || !supportsCapability(info.Capabilities, protocol.CapabilityScreenPush) {
		return nil, newProtocolError("SCREEN_PUSH_UNSUPPORTED", "device did not advertise screen.push capability")
	}
	return record, nil
}

// operatorScreenshotSession 查出操作者自己持有的会话（用于取图查询）。
func (s *Service) operatorScreenshotSession(caller *Caller, sessionID string) (*session.Session, error) {
	if caller.Role != RoleOperator {
		return nil, newProtocolError("NOT_OPERATOR", "only an authenticated operator can fetch pushed screenshots")
	}
	record, err := s.accessibleSession(caller, sessionID)
	if err != nil {
		return nil, err
	}
	if record.OperatorConnectionID != caller.ConnectionID {
		return nil, newProtocolError("PERMISSION_DENIED", "connection does not own the session")
	}
	if !record.HasPermission(session.PermissionReadFile) {
		return nil, newProtocolError("PERMISSION_DENIED", "session does not grant read_file permission")
	}
	info, ok := s.devices.Get(record.DeviceID)
	if !ok || !supportsCapability(info.Capabilities, protocol.CapabilityScreenPush) {
		return nil, newProtocolError("UNSUPPORTED_CLIENT", "device does not advertise screen.push; ask the owner to upgrade the client")
	}
	return record, nil
}

// rejectWindow 是每个连接每秒最多回几帧 screen_frame_rejected 的轻量限频。
type rejectWindow struct {
	start time.Time
	count int
}

const (
	rejectBurst = 5
	rejectEvery = time.Second
)

// rejectScreenFrame 只针对设备数据面错误回 screen_frame_rejected，不断开连接。
func (s *Service) rejectScreenFrame(caller *Caller, sessionID, frameID string, err error) error {
	code, message := screenshotPushError(err)
	var protocolErr *protocolError
	if errors.As(err, &protocolErr) {
		code, message = protocolErr.code, protocolErr.message
	}
	// 拒绝帧本身要限频：连续异常帧不能把出站队列打满。
	now := time.Now()
	s.rejectMu.Lock()
	window := s.rejectAt[caller.ConnectionID]
	if window == nil || now.Sub(window.start) > rejectEvery {
		window = &rejectWindow{start: now}
		s.rejectAt[caller.ConnectionID] = window
	}
	window.count++
	suppressed := window.count > rejectBurst
	s.rejectMu.Unlock()
	if suppressed {
		return nil
	}
	s.send(caller.ConnectionID, protocol.Message{
		Type:      protocol.TypeScreenFrameRejected,
		SessionID: sessionID,
		FrameID:   frameID,
		Code:      code,
		Message:   message,
	})
	return nil
}

// handleScreenFrame 处理设备主动推流的三类数据帧：begin / chunk / unchanged。
func (s *Service) handleScreenFrame(caller *Caller, message protocol.Message) error {
	if err := s.requireIDs("session_id", message.SessionID); err != nil {
		return err
	}
	if _, err := s.authorizeDeviceScreenshotPush(caller, message.SessionID); err != nil {
		frameID := message.FrameID
		if message.Screenshot != nil {
			frameID = message.Screenshot.FrameID
		}
		return s.rejectScreenFrame(caller, message.SessionID, frameID, err)
	}
	switch message.Type {
	case protocol.TypeScreenFrameBegin:
		if message.Screenshot == nil {
			return s.rejectScreenFrame(caller, message.SessionID, message.FrameID, screenshotpush.ErrInvalidFrame)
		}
		meta := *message.Screenshot
		if err := s.screenshots.Begin(caller.ConnectionID, message.SessionID, meta); err != nil {
			return s.rejectScreenFrame(caller, message.SessionID, meta.FrameID, err)
		}
		return nil
	case protocol.TypeScreenFrameChunk:
		data, err := base64.StdEncoding.DecodeString(message.Data)
		if err != nil {
			return s.rejectScreenFrame(caller, message.SessionID, message.FrameID, screenshotpush.ErrInvalidFrame)
		}
		if err := s.screenshots.Chunk(caller.ConnectionID, message.SessionID, message.FrameID,
			message.Sequence, data, message.EOF); err != nil {
			return s.rejectScreenFrame(caller, message.SessionID, message.FrameID, err)
		}
		return nil
	case protocol.TypeScreenFrameUnchanged:
		if err := s.screenshots.Unchanged(caller.ConnectionID, message.SessionID,
			message.FrameID, message.Sequence); err != nil {
			return s.rejectScreenFrame(caller, message.SessionID, message.FrameID, err)
		}
		return nil
	default:
		return newProtocolError("UNKNOWN_MESSAGE", "unsupported message type")
	}
}

// sendScreenPushHint 在操作者等待新帧时提示设备立即抓一帧；限频由管理器负责。
func (s *Service) sendScreenPushHint(record *session.Session) {
	if record == nil || record.DeviceConnectionID == "" || s.screenshots == nil {
		return
	}
	info, ok := s.devices.Get(record.DeviceID)
	if !ok || !supportsCapability(info.Capabilities, protocol.CapabilityScreenPush) {
		return
	}
	if !s.screenshots.AllowHint(record.ID) {
		return
	}
	s.send(record.DeviceConnectionID, protocol.Message{
		Type:      protocol.TypeScreenPushHint,
		SessionID: record.ID,
		HorizonMS: 1500,
		Reason:    "operator_waiting",
	})
}

// handleGetPushedScreenshot 处理操作者的元数据查询。
func (s *Service) handleGetPushedScreenshot(caller *Caller, message protocol.Message) error {
	if err := s.requireIDs("session_id", message.SessionID); err != nil {
		return err
	}
	record, err := s.operatorScreenshotSession(caller, message.SessionID)
	if err != nil {
		return err
	}
	// 会话已过期/终止时防御性清空，不等 janitor 下一拍。
	live := (record.Status == session.StatusApproved || record.Status == session.StatusActive) && time.Now().Before(record.ExpiresAt)
	if !live {
		s.screenshots.ForgetSession(record.ID)
	}
	snap := s.screenshots.Snapshot(record.ID, message.AfterSequence)
	response := protocol.Message{
		Type:           protocol.TypePushedScreenshot,
		SessionID:      record.ID,
		Status:         snap.Status,
		LatestSequence: snap.LatestSequence,
		AgeMS:          snap.AgeMS,
		Stale:          snap.Stale,
		ServerTime:     time.Now().Unix(),
	}
	if snap.Frame != nil {
		meta := *snap.Frame
		response.Screenshot = &meta
	}
	if live && (snap.Status == "no_new_frame" || snap.Status == "no_frame" || snap.Stale) {
		s.sendScreenPushHint(record)
	}
	return s.sendResponse(caller, message, response)
}

// handleFetchPushedScreenshot 只从平台内存缓存分块返回最新帧，不访问设备。
func (s *Service) handleFetchPushedScreenshot(caller *Caller, message protocol.Message) error {
	if err := s.requireIDs("session_id", message.SessionID, "request_id", message.RequestID); err != nil {
		return err
	}
	record, err := s.operatorScreenshotSession(caller, message.SessionID)
	if err != nil {
		return err
	}
	live := (record.Status == session.StatusApproved || record.Status == session.StatusActive) && time.Now().Before(record.ExpiresAt)
	var meta protocol.ScreenshotFrame
	var data []byte
	var fetchErr error
	if live {
		meta, data, fetchErr = s.screenshots.Fetch(record.ID)
	} else {
		s.screenshots.ForgetSession(record.ID)
		fetchErr = screenshotpush.ErrNoFrame
	}
	if fetchErr != nil {
		return s.sendResponse(caller, message, protocol.Message{
			Type:      protocol.TypePushedScreenshotResult,
			SessionID: record.ID,
			RequestID: message.RequestID,
			Status:    "no_frame",
			Reason:    "no_frame",
		})
	}
	chunkSize := s.config.ScreenshotPushChunkBytes
	if chunkSize <= 0 {
		chunkSize = 64 << 10
	}
	total := len(data)
	for offset, sequence := 0, uint64(1); offset < total; offset, sequence = offset+chunkSize, sequence+1 {
		end := offset + chunkSize
		if end > total {
			end = total
		}
		s.send(caller.ConnectionID, protocol.Message{
			Type:      protocol.TypePushedScreenshotChunk,
			SessionID: record.ID,
			RequestID: message.RequestID,
			Sequence:  sequence,
			Data:      base64.StdEncoding.EncodeToString(data[offset:end]),
			EOF:       end >= total,
		})
	}
	return s.sendResponse(caller, message, protocol.Message{
		Type:        protocol.TypePushedScreenshotResult,
		SessionID:   record.ID,
		RequestID:   message.RequestID,
		Status:      "succeeded",
		Screenshot:  &meta,
		FileSize:    int64(total),
		FileSHA256:  meta.SHA256,
		ResultKnown: true,
	})
}
