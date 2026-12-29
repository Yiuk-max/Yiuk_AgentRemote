package core

import (
	"strings"

	"agentremote/internal/platform/audit"
	"agentremote/internal/platform/device"
	"agentremote/internal/platform/protocol"
	"agentremote/internal/platform/session"
	"agentremote/internal/platform/task"
	"agentremote/internal/platform/transfer"
)

// handleRequestSession 申请一个会话：带当前临时密码进来的直接批准，不带则转审批。
//
// 授权模型只有一条：**临时密码就是授权凭证**。设备所有者把密码交给谁，
// 就等于允许谁在这个密码的有效期内建立会话；没有密码的申请转成审批请求，
// 由所有者在客户端上点批准。这里没有“设备侧开关”之类的第二道闸，
// 限制风险靠的是密码 TTL、活动面板可见性和所有者随时终止。
func (s *Service) handleRequestSession(caller *Caller, message protocol.Message) error {
	if err := s.requireIDs("device_id", message.DeviceID); err != nil {
		return err
	}
	if caller.Role == RoleDevice {
		if caller.DeviceID == message.DeviceID {
			return newProtocolError("SELF_SESSION", "a device cannot request a session to itself")
		}
		return newProtocolError("NOT_OPERATOR", "a device connection cannot request sessions to other devices")
	}
	if strings.TrimSpace(message.Purpose) == "" || len(message.Purpose) > s.config.PurposeMaxLen {
		return newProtocolError("INVALID_ARGUMENT", "purpose is required and bounded")
	}
	var err error
	info, ok := s.devices.Get(message.DeviceID)
	if !ok {
		return s.deviceProtocolError(device.ErrDeviceNotFound)
	}
	passwordVerified := false
	if message.TemporaryPassword != "" {
		info, err = s.devices.VerifyPassword(message.DeviceID, message.TemporaryPassword)
		if err != nil {
			s.audit.Warn("temporary_password_rejected", "device", audit.RedactID(message.DeviceID), "code", auditErrorCode(err))
			return s.deviceProtocolError(err)
		}
		passwordVerified = true
	} else if s.config.AutoApprove {
		passwordVerified = true
	}
	deviceConnectionID, ok := s.devices.OnlineConnection(info.ID)
	// 设备表里的在线连接可能是崩溃前残留的：直接问接入层这条连接还在不在。
	if !ok || !s.link.Alive(deviceConnectionID) {
		return newProtocolError("DEVICE_OFFLINE", "device is not online")
	}

	sessionRecord, err := s.sessions.Create(newID(), session.CreateRequest{
		DeviceID:             info.ID,
		OperatorConnectionID: caller.ConnectionID,
		OperatorIdentity:     caller.OperatorIdentity,
		DeviceConnectionID:   deviceConnectionID,
		OperatorLabel:        s.operatorDisplayName(caller),
		OperatorSource:       caller.RemoteAddr,
		Purpose:              message.Purpose,
		PasswordVerified:     passwordVerified,
	})
	if err != nil {
		return s.sessionProtocolError(err)
	}
	s.devices.AddSession(info.ID, sessionRecord.ID)
	s.audit.Event("session_created", "session", audit.RedactID(sessionRecord.ID), "device", audit.RedactID(sessionRecord.DeviceID), "status", string(sessionRecord.Status))

	// 即使已经直接批准，设备也必须知道这个会话存在，否则所有者既看不到也停不掉。
	if sessionRecord.Status == session.StatusPendingApproval {
		s.send(sessionRecord.DeviceConnectionID, sessionMessage(protocol.TypeSessionRequest, sessionRecord, false))
	} else {
		s.notifySessionStatus(sessionRecord)
	}
	created := sessionMessage(protocol.TypeSessionCreated, sessionRecord, false)
	s.attachSessionDeviceInfo(&created)
	return s.sendResponse(caller, message, created)
}

func (s *Service) handleApproveSession(caller *Caller, message protocol.Message) error {
	if caller.Role != RoleDevice {
		return newProtocolError("NOT_DEVICE", "only the target device can approve a session")
	}
	if err := s.requireIDs("session_id", message.SessionID); err != nil {
		return err
	}
	if err := s.checkDeviceSessionOwnership(caller, message.SessionID); err != nil {
		return err
	}
	// 设备批准时可以把自己的当前临时密码一起交上来，由服务端转给操作者，
	// 让它在密码有效期内断线后直接重连（direct），不必再申请一次审批。
	// 交上来的必须是设备当前的密码：校验不过就只批准、不转交，避免把无效凭据给出去。
	// 校验放在批准之前，密码和 approved 状态在同一把锁里写入，不留“已批准但没凭据”的窗口。
	operatorPassword := message.TemporaryPassword
	if operatorPassword != "" && len(operatorPassword) > maxTemporaryPasswordLen {
		operatorPassword = ""
	}
	if operatorPassword != "" {
		if _, verifyErr := s.devices.VerifyPassword(caller.DeviceID, operatorPassword); verifyErr != nil {
			s.audit.Warn("approval_password_rejected", "session", audit.RedactID(message.SessionID),
				"device", audit.RedactID(caller.DeviceID), "code", auditErrorCode(verifyErr))
			operatorPassword = ""
		}
	}
	sessionRecord, err := s.sessions.Approve(message.SessionID, caller.ConnectionID, operatorPassword)
	if err != nil {
		return s.sessionProtocolError(err)
	}
	s.notifySessionStatus(sessionRecord)
	s.audit.Event("session_approved", "session", audit.RedactID(sessionRecord.ID), "device", audit.RedactID(sessionRecord.DeviceID))
	if operatorPassword != "" {
		s.notifyOperatorApproval(sessionRecord, operatorPassword)
		s.audit.Event("approval_password_shared", "session", audit.RedactID(sessionRecord.ID),
			"device", audit.RedactID(caller.DeviceID))
	}
	return s.sendResponse(caller, message, sessionMessage(protocol.TypeSessionStatus, sessionRecord, false))
}

func (s *Service) handleRejectSession(caller *Caller, message protocol.Message) error {
	if caller.Role != RoleDevice {
		return newProtocolError("NOT_DEVICE", "only the target device can reject a session")
	}
	if err := s.requireIDs("session_id", message.SessionID); err != nil {
		return err
	}
	if err := s.checkDeviceSessionOwnership(caller, message.SessionID); err != nil {
		return err
	}
	reason := message.Message
	if reason == "" {
		reason = "rejected_by_owner"
	}
	if len(reason) > s.config.CloseReasonMaxLen {
		reason = reason[:s.config.CloseReasonMaxLen]
	}
	sessionRecord, err := s.sessions.Reject(message.SessionID, caller.ConnectionID, reason)
	if err != nil {
		return s.sessionProtocolError(err)
	}
	s.devices.RemoveSession(sessionRecord.DeviceID, sessionRecord.ID)
	if s.screenshots != nil {
		s.screenshots.ForgetSession(sessionRecord.ID)
	}
	s.notifySessionStatus(sessionRecord)
	s.audit.Event("session_rejected", "session", audit.RedactID(sessionRecord.ID), "device", audit.RedactID(sessionRecord.DeviceID))
	return s.sendResponse(caller, message, sessionMessage(protocol.TypeSessionStatus, sessionRecord, false))
}

// 获取会话状态
func (s *Service) handleGetSessionStatus(caller *Caller, message protocol.Message) error {
	if err := s.requireIDs("session_id", message.SessionID); err != nil {
		return err
	}
	sessionRecord, err := s.accessibleSession(caller, message.SessionID)
	if err != nil {
		return err
	}
	// 批准的临时密码只回传给操作者本人，用于断线后直接重连。
	response := sessionMessage(protocol.TypeSessionStatus, sessionRecord,
		caller.ConnectionID == sessionRecord.OperatorConnectionID)
	s.attachSessionDeviceInfo(&response)
	response.ActiveSessions = s.sessions.CountOpenByDevice(sessionRecord.DeviceID)
	return s.sendResponse(caller, message, response)
}

// 打开会话通道
func (s *Service) handleOpenSessionChannel(caller *Caller, message protocol.Message) error {
	if err := s.requireIDs("session_id", message.SessionID); err != nil {
		return err
	}
	sessionRecord, err := s.accessibleSession(caller, message.SessionID)
	if err != nil {
		return err
	}
	if caller.ConnectionID == sessionRecord.OperatorConnectionID {
		sessionRecord, err = s.sessions.Activate(sessionRecord.ID, caller.ConnectionID)
		if err != nil {
			return s.sessionProtocolError(err)
		}
		s.notifySessionStatus(sessionRecord)
	}
	// 操作者本人拿通道时顺带拿回批准的临时密码，断线后可以直接重连。
	response := sessionMessage(protocol.TypeSessionStatus, sessionRecord,
		caller.ConnectionID == sessionRecord.OperatorConnectionID)
	s.attachSessionDeviceInfo(&response)
	return s.sendResponse(caller, message, response)
}

// 关闭会话
func (s *Service) handleCloseSession(caller *Caller, message protocol.Message) error {
	if err := s.requireIDs("session_id", message.SessionID); err != nil {
		return err
	}
	sessionRecord, err := s.accessibleSession(caller, message.SessionID)
	if err != nil {
		return err
	}
	reason := "closed_by_operator"
	if caller.Role == RoleDevice {
		reason = "closed_by_device"
	}
	closedSession, err := s.closeSessionRecord(sessionRecord, reason, caller.Role != RoleDevice)
	if err != nil {
		return s.sessionProtocolError(err)
	}
	return s.sendResponse(caller, message, sessionMessage(protocol.TypeSessionStatus, closedSession, false))
}

func (s *Service) closeSessionRecord(sessionRecord *session.Session, reason string, notifyDevice bool) (*session.Session, error) {
	closedSession, err := s.sessions.Close(sessionRecord.ID, reason)
	if err != nil {
		return nil, err
	}
	s.devices.RemoveSession(closedSession.DeviceID, closedSession.ID)
	if s.screenshots != nil {
		s.screenshots.ForgetSession(closedSession.ID)
	}
	s.clearTaskQueue(closedSession.ID)
	finishedTasks := s.tasks.FinishSession(closedSession.ID, task.StatusCancelled)
	cancelledTransfers := s.finishSessionTransfers(closedSession.ID, transfer.StatusCancelled)
	// Ask the device to stop local processes when the operator closed the
	// session, and tell the operator when the device closed it.
	if notifyDevice {
		s.send(closedSession.DeviceConnectionID, protocol.Message{
			Type:      protocol.TypeCloseSession,
			SessionID: closedSession.ID,
			DeviceID:  closedSession.DeviceID,
			Code:      "SESSION_CLOSED",
			Message:   reason,
		})
	}
	s.notifySessionStatus(closedSession)
	for _, commandTask := range finishedTasks {
		s.send(closedSession.OperatorConnectionID, commandResultMessage(commandTask))
	}
	for _, resultMessage := range cancelledTransfers {
		s.send(closedSession.OperatorConnectionID, resultMessage)
	}
	s.audit.Event("session_closed", "session", audit.RedactID(closedSession.ID), "device", audit.RedactID(closedSession.DeviceID), "reason", reason)
	return closedSession, nil
}

// 撤销设备的所有会话
func (s *Service) revokeDeviceSessions(deviceID, reason string) {
	s.terminateInterruptedSessions(s.sessions.RevokeByDevice(deviceID, reason))
}

// 判断是否能直接访问会话
func (s *Service) canAccessSession(caller *Caller, sessionRecord *session.Session) bool {
	if sessionRecord == nil {
		return false
	}
	if caller.ConnectionID == sessionRecord.OperatorConnectionID {
		return true
	}
	return caller.Role == RoleDevice && caller.DeviceID == sessionRecord.DeviceID && caller.ConnectionID == sessionRecord.DeviceConnectionID
}

// 获取连接的标签
func (s *Service) operatorDisplayName(caller *Caller) string {
	if caller.DisplayName != "" {
		return caller.DisplayName
	}
	return audit.RedactID(caller.ConnectionID)
}
