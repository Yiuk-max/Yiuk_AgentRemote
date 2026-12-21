package core

import (
	"errors"

	"agentremote/internal/platform/audit"
	"agentremote/internal/platform/protocol"
	"agentremote/internal/platform/session"
)

func (s *Service) ownedSessions(caller *Caller) []*session.Session {
	if caller.OperatorIdentity != "" {
		return s.sessions.ListByOperator(caller.OperatorIdentity)
	}
	var out []*session.Session
	for _, record := range s.sessions.List() {
		if record.OperatorConnectionID == caller.ConnectionID && !terminalSession(record.Status) {
			out = append(out, record)
		}
	}
	return out
}

func terminalSession(status session.Status) bool {
	return status == session.StatusClosed || status == session.StatusRejected ||
		status == session.StatusExpired || status == session.StatusInterrupted
}

func (s *Service) handleListSessions(caller *Caller, message protocol.Message) error {
	if caller.Role != RoleOperator {
		return newProtocolError("NOT_OPERATOR", "only an operator can list owned sessions")
	}
	records := s.ownedSessions(caller)
	items := make([]protocol.SessionInfo, 0, len(records))
	for _, record := range records {
		items = append(items, protocolSessionInfo(record))
	}
	return s.sendResponse(caller, message, protocol.Message{Type: protocol.TypeSessionList, Sessions: items})
}

func (s *Service) handleTakeoverSession(caller *Caller, message protocol.Message) error {
	if caller.Role != RoleOperator || caller.OperatorIdentity == "" {
		return newProtocolError("RECOVERY_IDENTITY_REQUIRED", "session recovery identity is unavailable")
	}
	if err := s.requireIDs("session_id", message.SessionID); err != nil {
		return err
	}
	record, err := s.sessions.Takeover(message.SessionID, caller.OperatorIdentity, caller.ConnectionID,
		operatorRecoveryGrace, s.link.Alive)
	if err != nil {
		if errors.Is(err, session.ErrOwnerConnected) {
			return newProtocolError("SESSION_OWNER_CONNECTED", "the previous session owner is still connected")
		}
		if errors.Is(err, session.ErrRecoveryExpired) {
			return newProtocolError("SESSION_RECOVERY_EXPIRED", "the session recovery window has expired; request a new session")
		}
		return s.sessionProtocolError(err)
	}
	s.audit.Event("operator_session_taken_over", "session", audit.RedactID(record.ID), "connection", audit.RedactID(record.OperatorConnectionID))
	return s.sendResponse(caller, message, sessionMessage(protocol.TypeSessionStatus, record, false))
}

func (s *Service) handleCloseMySessions(caller *Caller, message protocol.Message) error {
	if caller.Role != RoleOperator {
		return newProtocolError("NOT_OPERATOR", "only an operator can close owned sessions")
	}
	records := s.ownedSessions(caller)
	closed := make([]protocol.SessionInfo, 0, len(records))
	for _, record := range records {
		closedRecord, err := s.closeSessionRecord(record, "closed_by_operator", true)
		if err != nil {
			return s.sessionProtocolError(err)
		}
		closed = append(closed, protocolSessionInfo(closedRecord))
	}
	return s.sendResponse(caller, message, protocol.Message{Type: protocol.TypeSessionList, Sessions: closed})
}
