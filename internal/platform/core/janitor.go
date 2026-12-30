package core

import (
	"time"

	"agentremote/internal/platform/audit"
	"agentremote/internal/platform/protocol"
	"agentremote/internal/platform/task"
	"agentremote/internal/platform/transfer"
)

// expireOperationsAndPruneDevices 结束过期操作并清理离线设备，由 Service.Run 的定时器驱动：
// 1. 会话过期处理：检查所有会话是否过期，如果过期，则从设备中移除该会话，并向设备发送关闭会话的消息，同时将任务状态标记为取消
// 2. 传输过期处理：检查所有文件传输任务是否过期，如果过期，则向操作端发送传输结果消息，并向设备发送取消文件下载的消息
// 3. 任务过期处理：检查所有命令执行任务是否过期，如果过期，则向操作端发送任务结果消息，并向设备发送取消命令的消息
// 4. 离线设备清理：清理长时间离线的设备，并记录清理的数量
// expireTransfers 通知操作者传输终态，并让设备取消仍在读写的传输。
func (s *Service) expireTransfers(expired []*transfer.Transfer, cancelType string,
	resultMessage func(*transfer.Transfer) protocol.Message, auditEvent string) {
	for _, expiredOperation := range expired {
		sessionRecord, ok := s.sessions.Get(expiredOperation.SessionID)
		if !ok {
			continue
		}
		s.send(sessionRecord.OperatorConnectionID, resultMessage(expiredOperation))
		s.send(sessionRecord.DeviceConnectionID, protocol.Message{
			Type: cancelType, SessionID: expiredOperation.SessionID, RequestID: expiredOperation.RequestID,
		})
		s.audit.Event(auditEvent, "session", audit.RedactID(expiredOperation.SessionID), "request", audit.RedactID(expiredOperation.RequestID))
	}
}

func (s *Service) expireOperationsAndPruneDevices() {
	s.finishDisconnectedOperatorSessions(s.sessions.ExpireDetached(operatorRecoveryGrace))
	expiredSessions := s.sessions.Expire()
	for _, sessionRecord := range expiredSessions {
		s.devices.RemoveSession(sessionRecord.DeviceID, sessionRecord.ID)
		if s.screenshots != nil {
			s.screenshots.ForgetSession(sessionRecord.ID)
		}
		// Expiry is also a device-side control event. Stop remote processes
		// before finalizing the task records so every client gets a chance to
		// terminate work that is still running locally.
		s.send(sessionRecord.DeviceConnectionID, protocol.Message{
			Type:      protocol.TypeCloseSession,
			SessionID: sessionRecord.ID,
			DeviceID:  sessionRecord.DeviceID,
			Code:      "SESSION_EXPIRED",
			Message:   "session expired",
		})
		s.clearTaskQueue(sessionRecord.ID)
		finishedTasks := s.tasks.FinishSession(sessionRecord.ID, task.StatusCancelled)
		s.notifySessionStatus(sessionRecord)
		for _, expiredOperation := range finishedTasks {
			s.send(sessionRecord.OperatorConnectionID, commandResultMessage(expiredOperation))
		}
		for _, resultMessage := range s.finishSessionTransfers(sessionRecord.ID, transfer.StatusCancelled) {
			s.send(sessionRecord.OperatorConnectionID, resultMessage)
		}
	}
	s.expireUserQuestions()
	if s.screenshots != nil {
		s.screenshots.Reap()
	}
	s.questions.Reap(s.config.TerminalRecordRetain())
	s.expireTransfers(s.uploads.Expire(), protocol.TypeCancelFileUpload, uploadResultMessage, "file_upload_timed_out")
	s.expireTransfers(s.downloads.Expire(), protocol.TypeCancelFileDownload, downloadResultMessage, "file_download_timed_out")
	for _, expiredQueued := range s.expireQueuedTasks(time.Now()) {
		sessionRecord, ok := s.sessions.Get(expiredQueued.sessionID)
		if !ok {
			continue
		}
		s.send(sessionRecord.OperatorConnectionID, protocol.Message{
			Type:        protocol.TypeCommandResult,
			SessionID:   expiredQueued.sessionID,
			RequestID:   expiredQueued.requestID,
			Status:      string(task.StatusTimedOut),
			ResultKnown: true,
		})
		s.audit.Event("command_queue_timed_out", "session", audit.RedactID(expiredQueued.sessionID), "request", audit.RedactID(expiredQueued.requestID))
	}
	for _, expiredOperation := range s.tasks.Expire() {
		sessionRecord, ok := s.sessions.Get(expiredOperation.SessionID)
		if !ok {
			continue
		}
		s.send(sessionRecord.OperatorConnectionID, commandResultMessage(expiredOperation))
		s.send(sessionRecord.DeviceConnectionID, protocol.Message{
			Type:      protocol.TypeCancelCommand,
			SessionID: expiredOperation.SessionID,
			RequestID: expiredOperation.RequestID,
		})
		s.audit.Event("command_timed_out", "session", audit.RedactID(expiredOperation.SessionID), "request", audit.RedactID(expiredOperation.RequestID))
		s.drainTaskQueue(expiredOperation.SessionID)
	}
	if removed := s.devices.RemoveExpiredOfflineDevices(time.Duration(s.config.OfflineDeviceKeepSec) * time.Second); removed > 0 {
		s.audit.Event("offline_devices_cleaned", "count", removed)
	}
	// 从未建立过会话的设备只是占着设备槽：长时间离线就释放成墓碑，
	// 原持有者仍然可以凭旧密码 reclaim 自己的码。
	if released := s.devices.ReleaseUnusedDevices(time.Duration(s.config.UnusedDeviceReleaseSec) * time.Second); released > 0 {
		s.audit.Event("unused_devices_released", "count", released)
	}
	// 终态任务/传输记录会一直留着给人查，但任务还带着输出分块，
	// 所以这里按保留时长回收，再按常驻输出上限从最老的终态任务开始淘汰。
	// 会话记录很小，且关闭后仍要能回答“状态是什么”，不在这里回收。
	retain := s.config.TerminalRecordRetain()
	if removedByAge, removedBySize := s.tasks.Reap(retain, s.config.TerminalOutputRetainBytes); removedByAge+removedBySize > 0 {
		s.audit.Event("terminal_tasks_reaped", "by_age", removedByAge, "by_size", removedBySize)
	}
	for _, transfers := range []*transfer.Manager{s.downloads, s.uploads} {
		if removed := transfers.Reap(retain); removed > 0 {
			s.audit.Event("terminal_transfers_reaped", "count", removed)
		}
	}
}
