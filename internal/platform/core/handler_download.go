package core

import (
	"errors"
	"strings"

	"agentremote/internal/platform/audit"
	"agentremote/internal/platform/protocol"
	"agentremote/internal/platform/session"
	"agentremote/internal/platform/transfer"
)

// 处理文件下载请求
func (s *Service) handleDownloadFile(caller *Caller, message protocol.Message) error {
	if err := s.requireIDs("session_id", message.SessionID, "request_id", message.RequestID); err != nil {
		return err
	}
	if strings.TrimSpace(message.RemotePath) == "" || len(message.RemotePath) > s.config.WorkingDirMaxLen {
		return newProtocolError("INVALID_ARGUMENT", "remote_path is required and bounded")
	}
	sessionRecord, err := s.authorizeForDevice(caller, message.SessionID, session.PermissionReadFile)
	if err != nil {
		return err
	}
	fileTransfer, created, err := s.downloads.Start(sessionRecord.ID, message.RequestID, message.CorrelationID, int64(s.config.MaxDownloadBytes), fileTransferTimeout)
	if err != nil {
		return s.transferProtocolError(err)
	}
	if !created {
		return newProtocolError("TRANSFER_IN_PROGRESS", "a download with this request id is already in progress")
	}
	if _, err := s.sessions.Activate(sessionRecord.ID, caller.ConnectionID); err != nil {
		s.downloads.Finish(sessionRecord.ID, fileTransfer.RequestID, transfer.StatusFailed, "", 0, true)
		return s.sessionProtocolError(err)
	}
	if !s.send(sessionRecord.DeviceConnectionID, protocol.Message{
		Type:       protocol.TypeDownloadFile,
		SessionID:  sessionRecord.ID,
		RequestID:  fileTransfer.RequestID,
		RemotePath: message.RemotePath,
	}) {
		s.downloads.Finish(sessionRecord.ID, fileTransfer.RequestID, transfer.StatusResultUnknown, "", 0, false)
		return newProtocolError("DEVICE_UNAVAILABLE", "could not deliver file request to device")
	}
	s.audit.Event("file_download_submitted", "session", audit.RedactID(sessionRecord.ID), "request", audit.RedactID(fileTransfer.RequestID), "device", audit.RedactID(sessionRecord.DeviceID))
	return nil
}

// 处理文件下载分片
func (s *Service) handleFileDownloadChunk(caller *Caller, message protocol.Message) error {
	if caller.Role != RoleDevice {
		return newProtocolError("NOT_DEVICE", "only the target device can send file chunks")
	}
	if err := s.requireIDs("session_id", message.SessionID, "request_id", message.RequestID); err != nil {
		return err
	}
	sessionRecord, err := s.deviceSession(caller, message.SessionID)
	if err != nil {
		return err
	}
	fileTransfer, err := s.downloads.RecordChunk(sessionRecord.ID, message.RequestID, message.Sequence, message.Data)
	if err != nil {
		if errors.Is(err, transfer.ErrSizeLimit) || errors.Is(err, transfer.ErrChunkLimit) {
			s.send(sessionRecord.OperatorConnectionID, downloadResultMessage(fileTransfer))
			s.send(sessionRecord.DeviceConnectionID, protocol.Message{
				Type: protocol.TypeCancelFileDownload, SessionID: sessionRecord.ID, RequestID: message.RequestID,
			})
			s.audit.Warn("file_download_limit_exceeded", "session", audit.RedactID(sessionRecord.ID), "request", audit.RedactID(message.RequestID))
		}
		return s.transferProtocolError(err)
	}
	s.send(sessionRecord.OperatorConnectionID, protocol.Message{
		Type:      protocol.TypeFileChunk,
		SessionID: sessionRecord.ID,
		RequestID: message.RequestID,
		Sequence:  message.Sequence,
		Data:      message.Data,
		EOF:       message.EOF,
	})
	return nil
}

// 处理文件下载结果
func (s *Service) handleFileDownloadResult(caller *Caller, message protocol.Message) error {
	if caller.Role != RoleDevice {
		return newProtocolError("NOT_DEVICE", "only the target device can report a file download result")
	}
	if err := s.requireIDs("session_id", message.SessionID, "request_id", message.RequestID); err != nil {
		return err
	}
	sessionRecord, err := s.deviceSession(caller, message.SessionID)
	if err != nil {
		return err
	}
	status, err := parseTerminalTransferStatus(message.Status)
	if err != nil {
		return newProtocolError("INVALID_ARGUMENT", err.Error())
	}
	if len(message.FileName) > 255 || len(message.FileSHA256) > 128 {
		return newProtocolError("INVALID_ARGUMENT", "file metadata is too long")
	}
	fileTransfer, err := s.downloads.Finish(sessionRecord.ID, message.RequestID, status, message.FileName, message.FileSize, message.ResultKnown)
	if err != nil {
		return s.transferProtocolError(err)
	}
	resultMessage := downloadResultMessage(fileTransfer)
	resultMessage.FileSHA256 = message.FileSHA256
	s.send(sessionRecord.OperatorConnectionID, resultMessage)
	s.audit.Event("file_download_finished", "session", audit.RedactID(sessionRecord.ID), "request", audit.RedactID(fileTransfer.RequestID), "status", string(fileTransfer.Status), "bytes", fileTransfer.TransferredBytes)
	return nil
}

// transferResultMessage 构造传输结果消息；下载失败时额外带稳定错误码。
func transferResultMessage(fileTransfer *transfer.Transfer, messageType, failedCode, failedMessage string) protocol.Message {
	if fileTransfer == nil {
		return protocol.Message{Type: messageType}
	}
	resultMessage := protocol.Message{
		Type:          messageType,
		SessionID:     fileTransfer.SessionID,
		RequestID:     fileTransfer.RequestID,
		CorrelationID: fileTransfer.CorrelationID,
		Status:        string(fileTransfer.Status),
		FileName:      fileTransfer.FileName,
		FileSize:      fileTransfer.TransferredBytes,
		ResultKnown:   fileTransfer.ResultKnown,
	}
	if failedCode != "" && fileTransfer.Status == transfer.StatusFailed {
		resultMessage.Code = failedCode
		resultMessage.Message = failedMessage
	}
	return resultMessage
}

func downloadResultMessage(fileTransfer *transfer.Transfer) protocol.Message {
	return transferResultMessage(fileTransfer, protocol.TypeFileDownloadResult, "FILE_TRANSFER_FAILED", "file download failed")
}
