package core

import (
	"strings"
	"time"

	"agentremote/internal/platform/audit"
	"agentremote/internal/platform/protocol"
	"agentremote/internal/platform/task"
)

// 处理命令执行请求
func (s *Service) handleExecuteCommand(caller *Caller, message protocol.Message) error {
	// 先进行参数、权限检查
	if err := s.requireIDs("session_id", message.SessionID, "request_id", message.RequestID); err != nil {
		return err
	}
	if strings.TrimSpace(message.Command) == "" || len(message.Command) > s.config.CommandMaxLen {
		return newProtocolError("INVALID_ARGUMENT", "command is required and bounded")
	}
	if len(message.WorkingDirectory) > s.config.WorkingDirMaxLen {
		return newProtocolError("INVALID_ARGUMENT", "working_directory is too long")
	}
	timeoutSeconds := message.TimeoutSeconds
	if timeoutSeconds <= 0 {
		timeoutSeconds = 60
	}
	if timeoutSeconds < 1 || timeoutSeconds > 3600 {
		return newProtocolError("INVALID_ARGUMENT", "timeout_seconds must be between 1 and 3600")
	}
	// 连接是否有权限执行命令，且绑定的设备仍然在线。
	sessionRecord, err := s.authorizeForDevice(caller, message.SessionID)
	if err != nil {
		return err
	}
	// 提交到设备：任务限额、request_id 幂等、会话激活、投递与回执都在 submitTask 里，
	// 与原生操作共用同一套语义（见 handler_native.go）。
	return s.submitTask(caller, taskSubmission{
		message: message,
		session: sessionRecord,
		frame: func(requestID string) protocol.Message {
			return protocol.Message{
				Type:             protocol.TypeExecuteCommand,
				SessionID:        sessionRecord.ID,
				RequestID:        requestID,
				Command:          message.Command,
				WorkingDirectory: message.WorkingDirectory,
				TimeoutSeconds:   timeoutSeconds,
			}
		},
		timeout:    time.Duration(timeoutSeconds) * time.Second,
		auditEvent: "command_submitted",
		deliverErr: "could not deliver command to device",
	})
}

// handleCommandOutput 处理设备回传的输出分块。
// 仅在写入新分块或首次进入截断状态时转发，避免截断后重复下发最后一帧（薄弱点 #8）。
func (s *Service) handleCommandOutput(caller *Caller, message protocol.Message) error {
	// 校验-----------------------------------------------------
	if caller.Role != RoleDevice {
		return newProtocolError("NOT_DEVICE", "only the target device can send command output")
	}
	if err := s.requireIDs("session_id", message.SessionID, "request_id", message.RequestID); err != nil {
		return err
	}
	sessionRecord, err := s.deviceSession(caller, message.SessionID)
	if err != nil {
		return err
	}
	// 校验完，开始处理业务---------------------------------------
	commandTask, appended, newlyTruncated, err := s.tasks.AppendOutputDetailed(sessionRecord.ID, message.RequestID, message.Stream, message.Data)
	if err != nil {
		return s.taskProtocolError(err)
	}
	if !appended && !newlyTruncated {
		return nil
	}
	sequence := uint64(0)
	data := ""
	if appended && len(commandTask.Chunks) > 0 {
		last := commandTask.Chunks[len(commandTask.Chunks)-1]
		sequence = last.Sequence
		data = last.Data
	}
	s.send(sessionRecord.OperatorConnectionID, protocol.Message{
		Type:        protocol.TypeCommandOutput,
		SessionID:   sessionRecord.ID,
		RequestID:   message.RequestID,
		Stream:      message.Stream,
		Data:        data,
		Sequence:    sequence,
		Truncated:   commandTask.Truncated,
		OutputBytes: commandTask.OutputBytes,
	})
	return nil
}

// 处理命令执行结果
func (s *Service) handleCommandResult(caller *Caller, message protocol.Message) error {
	// 校验-----------------------------------------------------
	if caller.Role != RoleDevice {
		return newProtocolError("NOT_DEVICE", "only the target device can report a command result")
	}
	if err := s.requireIDs("session_id", message.SessionID, "request_id", message.RequestID); err != nil {
		return err
	}
	sessionRecord, err := s.deviceSession(caller, message.SessionID)
	if err != nil {
		return err
	}
	status, err := parseTerminalTaskStatus(message.Status)
	if err != nil {
		return newProtocolError("INVALID_ARGUMENT", err.Error())
	}
	// 校验完，开始处理业务---------------------------------------
	// 终端状态的任务结果上报，可能是设备主动上报，也可能是操作者取消命令导致的终态
	resultKnown := message.ResultKnown || status != task.StatusResultUnknown
	commandTask, err := s.tasks.Finish(sessionRecord.ID, message.RequestID, status, message.ExitCode, resultKnown)
	if err != nil {
		return s.taskProtocolError(err)
	}
	s.send(sessionRecord.OperatorConnectionID, commandResultMessage(commandTask))
	s.audit.Event("command_finished", "session", audit.RedactID(sessionRecord.ID), "request", audit.RedactID(commandTask.RequestID), "status", string(commandTask.Status), "truncated", commandTask.Truncated)
	s.drainTaskQueue(sessionRecord.ID)
	return nil
}

// 处理获取命令执行结果
func (s *Service) handleGetCommandResult(caller *Caller, message protocol.Message) error {
	// 校验-----------------------------------------------------
	if err := s.requireIDs("session_id", message.SessionID, "request_id", message.RequestID); err != nil {
		return err
	}
	sessionRecord, err := s.accessibleSession(caller, message.SessionID)
	if err != nil {
		return err
	}
	// 校验完，开始处理业务---------------------------------------
	// 获取命令执行结果，可能是终态，也可能是中间态
	// 按协议帧上限的一半切页，留足 JSON 编码与转义余量（薄弱点 #3）。
	pageBudget := s.config.MaxFrameBytes / 2
	if pageBudget < 16<<10 {
		pageBudget = 16 << 10
	}
	view, err := s.tasks.ResultFromCursorBudget(sessionRecord.ID, message.RequestID, message.Cursor, pageBudget)
	if err != nil {
		if err == task.ErrNotFound && s.hasQueuedTask(sessionRecord.ID, message.RequestID) {
			return s.sendResponse(caller, message, protocol.Message{
				Type:        protocol.TypeCommandResult,
				SessionID:   sessionRecord.ID,
				RequestID:   message.RequestID,
				Status:      string(task.StatusQueued),
				ResultKnown: false,
				NextCursor:  0,
			})
		}
		return s.taskProtocolError(err)
	}
	chunks := make([]protocol.OutputChunk, 0, len(view.Chunks))
	for _, chunk := range view.Chunks {
		chunks = append(chunks, protocol.OutputChunk{Stream: chunk.Stream, Sequence: chunk.Sequence, Data: chunk.Data})
	}
	commandTask := view.Task
	return s.sendResponse(caller, message, protocol.Message{
		Type:        protocol.TypeCommandResult,
		SessionID:   commandTask.SessionID,
		RequestID:   commandTask.RequestID,
		Status:      string(commandTask.Status),
		ExitCode:    commandTask.ExitCode,
		ResultKnown: commandTask.ResultKnown,
		Truncated:   commandTask.Truncated,
		OutputBytes: commandTask.OutputBytes,
		Chunks:      chunks,
		NextCursor:  view.NextCursor,
	})
}

// 处理取消命令执行请求
func (s *Service) handleCancelCommand(caller *Caller, message protocol.Message) error {
	// 校验-----------------------------------------------------
	if err := s.requireIDs("session_id", message.SessionID, "request_id", message.RequestID); err != nil {
		return err
	}
	sessionRecord, err := s.accessibleSession(caller, message.SessionID)
	if err != nil {
		return err
	}
	if s.cancelQueuedTask(sessionRecord.ID, message.RequestID) {
		s.audit.Event("command_cancel_requested", "session", audit.RedactID(sessionRecord.ID), "request", audit.RedactID(message.RequestID), "status", string(task.StatusCancelled), "from_queue", true)
		return s.sendResponse(caller, message, protocol.Message{
			Type:      protocol.TypeCommandCanceled,
			SessionID: sessionRecord.ID,
			RequestID: message.RequestID,
			Status:    string(task.StatusCancelled),
		})
	}
	commandTask, err := s.tasks.RequestCancel(sessionRecord.ID, message.RequestID)
	if err != nil {
		return s.taskProtocolError(err)
	}
	// 设备主动取消意味着本地进程已经在停止了。
	if caller.Role == RoleDevice && sessionRecord.DeviceID == caller.DeviceID {
		commandTask, err = s.tasks.Finish(sessionRecord.ID, message.RequestID, task.StatusCancelled, nil, true)
		if err != nil {
			return s.taskProtocolError(err)
		}
		s.send(sessionRecord.OperatorConnectionID, commandResultMessage(commandTask))
		s.drainTaskQueue(sessionRecord.ID)
	} else {
		if !s.send(sessionRecord.DeviceConnectionID, protocol.Message{
			Type:      protocol.TypeCancelCommand,
			SessionID: sessionRecord.ID,
			RequestID: message.RequestID,
		}) {
			commandTask, _ = s.tasks.Finish(sessionRecord.ID, message.RequestID, task.StatusResultUnknown, nil, false)
			s.drainTaskQueue(sessionRecord.ID)
		}
	}
	s.audit.Event("command_cancel_requested", "session", audit.RedactID(sessionRecord.ID), "request", audit.RedactID(message.RequestID), "status", string(commandTask.Status))
	return s.sendResponse(caller, message, protocol.Message{
		Type:      protocol.TypeCommandCanceled,
		SessionID: sessionRecord.ID,
		RequestID: message.RequestID,
		Status:    string(commandTask.Status),
	})
}

// 任务结果消息
func commandResultMessage(commandTask *task.Task) protocol.Message {
	if commandTask == nil {
		return protocol.Message{Type: protocol.TypeCommandResult}
	}
	return protocol.Message{
		Type:        protocol.TypeCommandResult,
		SessionID:   commandTask.SessionID,
		RequestID:   commandTask.RequestID,
		Status:      string(commandTask.Status),
		ExitCode:    commandTask.ExitCode,
		Truncated:   commandTask.Truncated,
		ResultKnown: commandTask.ResultKnown,
		OutputBytes: commandTask.OutputBytes,
	}
}
