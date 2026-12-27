package core

import (
	"crypto/sha256"
	"encoding/hex"
	"errors"
	"sort"
	"time"

	"agentremote/internal/platform/audit"
	"agentremote/internal/platform/auth"
	"agentremote/internal/platform/device"
	"agentremote/internal/platform/protocol"
	"agentremote/internal/platform/session"
)

const (
	maxTemporaryPasswordLen = 256
	fileTransferTimeout     = 5 * time.Minute
)

// requireIDs 校验必需的标识字段，顺序与逐项 validateID 一致。
func (s *Service) requireIDs(pairs ...string) error {
	for index := 0; index+1 < len(pairs); index += 2 {
		if err := s.validateID(pairs[index], pairs[index+1]); err != nil {
			return newProtocolError("INVALID_ARGUMENT", err.Error())
		}
	}
	return nil
}

func validateTemporaryPassword(password string) error {
	if password != "" && len(password) < 32 {
		return newProtocolError("WEAK_TEMPORARY_PASSWORD", "temporary password must be at least 32 characters")
	}
	if len(password) > maxTemporaryPasswordLen {
		return newProtocolError("INVALID_ARGUMENT", "temporary password is too long")
	}
	return nil
}

// tempPasswordTTL 计算临时密码的 TTL：请求值会被限制在配置的上下限之间。
func (s *Service) tempPasswordTTL(expiresAt int64) time.Duration {
	ttl := s.config.TempPasswordTTL()
	if expiresAt <= 0 {
		return ttl
	}
	requested := time.Until(time.Unix(expiresAt, 0))
	if requested < s.config.MinTempPasswordTTL() {
		requested = s.config.MinTempPasswordTTL()
	}
	if requested > s.config.MaxTempPasswordTTL() {
		requested = s.config.MaxTempPasswordTTL()
	}
	return requested
}

// authorizeForDevice 校验会话授权以及会话绑定的设备仍然在线。
func (s *Service) authorizeForDevice(caller *Caller, sessionID, permission string) (*session.Session, error) {
	previous, _ := s.sessions.Get(sessionID)
	sessionRecord, err := s.sessions.Authorize(sessionID, caller.ConnectionID, permission)
	if err != nil {
		return nil, s.sessionProtocolError(err)
	}
	deviceConnectionID, ok := s.devices.OnlineConnection(sessionRecord.DeviceID)
	if !ok || deviceConnectionID != sessionRecord.DeviceConnectionID {
		return nil, newProtocolError("DEVICE_OFFLINE", "device is no longer online")
	}
	if previous != nil && !previous.ExpiresAt.Equal(sessionRecord.ExpiresAt) {
		s.notifySessionStatus(sessionRecord)
	}
	return sessionRecord, nil
}

// deviceSession 查出属于当前设备连接的会话；不是该设备持有的会话一律按不存在处理。
func (s *Service) deviceSession(caller *Caller, sessionID string) (*session.Session, error) {
	sessionRecord, ok := s.sessions.Get(sessionID)
	if !ok || sessionRecord.DeviceID != caller.DeviceID || sessionRecord.DeviceConnectionID != caller.ConnectionID {
		return nil, newProtocolError("SESSION_NOT_FOUND", "session not found")
	}
	return sessionRecord, nil
}

// checkDeviceSessionOwnership：会话存在时必须是当前设备连接持有的那个。
// 不存在时放行，由下游按正常错误路径处理（批准/拒绍的幂等语义）。
func (s *Service) checkDeviceSessionOwnership(caller *Caller, sessionID string) error {
	if existing, ok := s.sessions.Get(sessionID); ok &&
		(existing.DeviceID != caller.DeviceID || existing.DeviceConnectionID != caller.ConnectionID) {
		return newProtocolError("SESSION_NOT_FOUND", "session not found")
	}
	return nil
}

// accessibleSession 查出当前连接可访问的会话（操作者本人或绑定的设备连接）。
func (s *Service) accessibleSession(caller *Caller, sessionID string) (*session.Session, error) {
	sessionRecord, ok := s.sessions.Get(sessionID)
	if !ok || !s.canAccessSession(caller, sessionRecord) {
		return nil, newProtocolError("SESSION_NOT_FOUND", "session not found")
	}
	return sessionRecord, nil
}
func (s *Service) dispatch(caller *Caller, message protocol.Message) error {
	if message.Version != protocol.Version { //网络协议版本比对
		return newFatalProtocolError("BAD_VERSION", "unsupported protocol version")
	}
	switch message.Type {
	case protocol.TypeAuthenticateOperator: //连接服务器使用服务
		return s.handleAuthenticateOperator(caller, message)
	case protocol.TypePing: //发心跳检测
		if caller.Role == RoleAnonymous {
			return newFatalProtocolError("AUTH_REQUIRED", "authenticate before sending other messages")
		}
		return s.sendResponse(caller, message, protocol.Message{Type: protocol.TypePong, Sequence: message.Sequence, ServerTime: time.Now().Unix()})
	case protocol.TypePong: //收到心跳检测，不用管
		return nil
	}
	if caller.Role == RoleAnonymous { //匿名状态不能使用，返回报错
		return newFatalProtocolError("AUTH_REQUIRED", "authenticate before sending other messages")
	}
	switch message.Type {
	case protocol.TypeRegisterDevice:
		return s.handleRegisterDevice(caller, message)
	case protocol.TypeDeviceHeartbeat:
		return s.handleDeviceHeartbeat(caller, message)
	case protocol.TypeUpdateTemporaryPassword:
		return s.handleUpdateTemporaryPassword(caller, message)
	case protocol.TypeRequestSession:
		return s.handleRequestSession(caller, message)
	case protocol.TypeApproveSession:
		return s.handleApproveSession(caller, message)
	case protocol.TypeRejectSession:
		return s.handleRejectSession(caller, message)
	case protocol.TypeGetCommandResult:
		return s.handleGetCommandResult(caller, message)
	case protocol.TypeDownloadFile:
		return s.handleDownloadFile(caller, message)
	case protocol.TypeFileChunk:
		return s.handleFileDownloadChunk(caller, message)
	case protocol.TypeFileDownloadResult:
		return s.handleFileDownloadResult(caller, message)
	case protocol.TypeUploadFile:
		return s.handleUploadFile(caller, message)
	case protocol.TypeFileUploadChunk:
		return s.handleFileUploadChunk(caller, message)
	case protocol.TypeFileUploadResult:
		return s.handleFileUploadResult(caller, message)
	case protocol.TypeCancelFileUpload:
		return s.handleCancelFileUpload(caller, message)
	case protocol.TypeSessionStatus:
		return s.handleGetSessionStatus(caller, message)
	case protocol.TypeOpenSessionChannel:
		return s.handleOpenSessionChannel(caller, message)
	case protocol.TypeAskUser:
		return s.handleAskUser(caller, message)
	case protocol.TypeGetUserReply:
		return s.handleGetUserReply(caller, message)
	case protocol.TypeUserReply, protocol.TypeUserQuestionFailed:
		return s.handleUserReply(caller, message)
	case protocol.TypeExecuteCommand:
		return s.handleExecuteCommand(caller, message)
	case protocol.TypeExecuteNative:
		return s.handleExecuteNative(caller, message)
	case protocol.TypeCommandOutput:
		return s.handleCommandOutput(caller, message)
	case protocol.TypeCommandResult:
		return s.handleCommandResult(caller, message)
	case protocol.TypeCancelCommand:
		return s.handleCancelCommand(caller, message)
	case protocol.TypeCloseSession:
		return s.handleCloseSession(caller, message)
	case protocol.TypeListDevices:
		return s.handleListDevices(caller, message)
	case protocol.TypeListSessions:
		return s.handleListSessions(caller, message)
	case protocol.TypeTakeoverSession:
		return s.handleTakeoverSession(caller, message)
	case protocol.TypeCloseMySessions:
		return s.handleCloseMySessions(caller, message)
	case protocol.TypeScreenFrameBegin, protocol.TypeScreenFrameChunk, protocol.TypeScreenFrameUnchanged:
		return s.handleScreenFrame(caller, message)
	case protocol.TypeGetPushedScreenshot:
		return s.handleGetPushedScreenshot(caller, message)
	case protocol.TypeFetchPushedScreenshot:
		return s.handleFetchPushedScreenshot(caller, message)
	default:
		return newProtocolError("UNKNOWN_MESSAGE", "unsupported message type")
	}
}

func (s *Service) handleAuthenticateOperator(caller *Caller, message protocol.Message) error {
	if caller.Role != RoleAnonymous {
		return newFatalProtocolError("ALREADY_AUTHENTICATED", "connection is already authenticated")
	}
	businessType := message.BusinessType
	if businessType == "" {
		businessType = protocol.BusinessAgentAssist
	}
	if businessType != protocol.BusinessAgentAssist {
		return newFatalProtocolError("BUSINESS_TYPE_NOT_SUPPORTED", "platform listener only accepts agent_assist traffic")
	}
	if message.IdentityType != "player" {
		return newFatalProtocolError("BAD_IDENTITY", "identity_type must be player")
	}
	if err := s.auth.Authenticate(caller.RemoteAddr, message.OperatorPassword); err != nil {
		s.audit.Warn("player_auth_failed", "remote", caller.RemoteAddr, "code", auditErrorCode(err))
		if errors.Is(err, auth.ErrRateLimited) {
			return newFatalProtocolError("RATE_LIMITED", "too many authentication attempts")
		}
		return newFatalProtocolError("BAD_PASSWORD", "player password is incorrect")
	}
	caller.Role = RoleOperator
	caller.BusinessType = businessType
	if message.OperatorIdentity != "" {
		identity, decodeErr := hex.DecodeString(message.OperatorIdentity)
		if decodeErr != nil || len(identity) != 32 {
			return newFatalProtocolError("INVALID_OPERATOR_IDENTITY", "operator recovery identity is invalid")
		}
		digest := sha256.Sum256(identity)
		caller.OperatorIdentity = hex.EncodeToString(digest[:])
		rebound := s.sessions.RebindOperator(caller.OperatorIdentity, caller.ConnectionID, operatorRecoveryGrace, s.link.Alive)
		if rebound > 0 {
			s.audit.Event("operator_sessions_rebound", "connection", audit.RedactID(caller.ConnectionID), "count", rebound)
		}
	}
	s.audit.Event("player_authenticated", "connection", audit.RedactID(caller.ConnectionID), "remote", caller.RemoteAddr)
	return s.sendResponse(caller, message, protocol.Message{
		Type:               protocol.TypeAuthenticated,
		ConnectionID:       caller.ConnectionID,
		BusinessType:       businessType,
		ServerCapabilities: protocol.ServerCapabilities(),
		ServerTime:         time.Now().Unix(),
	})
}

func (s *Service) handleRegisterDevice(caller *Caller, message protocol.Message) error {
	if caller.Role != RoleOperator {
		if caller.Role == RoleDevice {
			return newProtocolError("ALREADY_REGISTERED", "connection already owns a device")
		}
		return newFatalProtocolError("AUTH_REQUIRED", "authenticate before registering a device")
	}
	if err := s.validateID("device_id", message.DeviceID); err != nil {
		return newProtocolError("INVALID_ARGUMENT", err.Error())
	}
	// 注册发生在认证之后，auth 的按 IP 限流覆盖不到这一步，而“密码不匹配就
	// 分配新码”会让一次注册就新建一个条目，所以这里单独限流。
	if s.registrations != nil && !s.registrations.Allow(caller.RemoteAddr) {
		s.audit.Warn("device_registration_rate_limited", "remote", caller.RemoteAddr, "device", audit.RedactID(message.DeviceID))
		return newProtocolError("RATE_LIMITED", "too many device registrations")
	}
	if len(message.DeviceName) > s.config.IdentifierMaxLen {
		return newProtocolError("INVALID_ARGUMENT", "device_name is too long")
	}
	if len(message.Platform) > 32 {
		return newProtocolError("INVALID_ARGUMENT", "platform is too long")
	}
	if len(message.ClientVersion) > 32 {
		return newProtocolError("INVALID_ARGUMENT", "client_version is too long")
	}
	capabilities, err := sanitizeCapabilities(message.Capabilities)
	if err != nil {
		return err
	}
	if err := validateTemporaryPassword(message.TemporaryPassword); err != nil {
		return err
	}

	// A stale online entry can survive a crash before the read loop notices
	// the disconnect. Clear it only when the owning connection is gone; the
	// device manager still requires the current temporary password below.
	if deviceConnectionID, ok := s.devices.OnlineConnection(message.DeviceID); ok && !s.link.Alive(deviceConnectionID) {
		s.devices.ForceOffline(message.DeviceID)
	}

	passwordTTL := s.tempPasswordTTL(message.ExpiresAt)

	info, generatedPassword, err := s.devices.Register(device.Registration{
		ID:              message.DeviceID,
		Name:            message.DeviceName,
		Platform:        message.Platform,
		TemporaryPass:   message.TemporaryPassword,
		PasswordVersion: message.PasswordVersion,
		TTL:             passwordTTL,
		ClientVersion:   message.ClientVersion,
		Capabilities:    capabilities,
	})
	if err != nil {
		s.audit.Warn("device_registration_failed", "device", audit.RedactID(message.DeviceID), "code", auditErrorCode(err))
		return s.deviceProtocolError(err)
	}
	if _, err := s.devices.SetOnline(info.ID, caller.ConnectionID); err != nil {
		s.audit.Warn("device_registration_failed", "device", audit.RedactID(info.ID), "code", auditErrorCode(err))
		return s.deviceProtocolError(err)
	}
	caller.Role = RoleDevice
	caller.DeviceID = info.ID
	caller.DisplayName = info.Name
	if info.ID != message.DeviceID {
		// 密码与请求的设备码不匹配时服务端会重新分配设备码；审计里必须同时留下
		// 请求值和实际值，否则一台设备“悄悄换了身份”事后无法追查。
		s.audit.Event("device_id_reassigned", "requested", audit.RedactID(message.DeviceID),
			"assigned", audit.RedactID(info.ID), "connection", audit.RedactID(caller.ConnectionID))
	}
	s.audit.Event("device_registered", "device", audit.RedactID(info.ID), "connection", audit.RedactID(caller.ConnectionID))

	deviceInfo := protocolDeviceInfo(info)
	return s.sendResponse(caller, message, protocol.Message{
		Type:               protocol.TypeDeviceRegistered,
		DeviceID:           info.ID,
		DeviceName:         info.Name,
		PasswordVersion:    info.PasswordVersion,
		ExpiresAt:          info.PasswordExpiresAt.Unix(),
		TemporaryPassword:  generatedPassword,
		Device:             &deviceInfo,
		ServerCapabilities: protocol.ServerCapabilities(),
		ServerTime:         time.Now().Unix(),
	})
}

func (s *Service) handleDeviceHeartbeat(caller *Caller, message protocol.Message) error {
	if caller.Role != RoleDevice {
		return newProtocolError("NOT_DEVICE", "only a registered device can send heartbeats")
	}
	info, err := s.devices.Heartbeat(caller.DeviceID, caller.ConnectionID)
	if err != nil {
		return s.deviceProtocolError(err)
	}
	return s.sendResponse(caller, message, protocol.Message{
		Type:           protocol.TypeHeartbeatAck,
		DeviceID:       info.ID,
		ActiveSessions: s.sessions.CountOpenByDevice(info.ID),
		ServerTime:     time.Now().Unix(),
	})
}

func (s *Service) handleUpdateTemporaryPassword(caller *Caller, message protocol.Message) error {
	if caller.Role != RoleDevice {
		return newProtocolError("NOT_DEVICE", "only a registered device can rotate its temporary password")
	}
	if err := validateTemporaryPassword(message.TemporaryPassword); err != nil {
		return err
	}
	passwordTTL := s.tempPasswordTTL(message.ExpiresAt)
	info, generatedPassword, err := s.devices.UpdatePassword(caller.DeviceID, message.TemporaryPassword, message.PasswordVersion, passwordTTL)
	if err != nil {
		return s.deviceProtocolError(err)
	}
	s.revokeDeviceSessions(info.ID, "temporary_password_updated")
	s.audit.Event("temporary_password_updated", "device", audit.RedactID(info.ID), "version", info.PasswordVersion)

	deviceInfo := protocolDeviceInfo(info)
	return s.sendResponse(caller, message, protocol.Message{
		Type:              protocol.TypeTemporaryPasswordUpdated,
		DeviceID:          info.ID,
		PasswordVersion:   info.PasswordVersion,
		ExpiresAt:         info.PasswordExpiresAt.Unix(),
		TemporaryPassword: generatedPassword,
		Device:            &deviceInfo,
		ServerTime:        time.Now().Unix(),
	})
}

func (s *Service) handleListDevices(caller *Caller, message protocol.Message) error {
	infos := s.devices.List()
	sort.Slice(infos, func(i, j int) bool { return infos[i].ID < infos[j].ID })
	devices := make([]protocol.DeviceInfo, 0, len(infos))
	for _, info := range infos {
		devices = append(devices, protocolDeviceInfo(info))
	}
	return s.sendResponse(caller, message, protocol.Message{Type: protocol.TypeDeviceList, Devices: devices})
}
