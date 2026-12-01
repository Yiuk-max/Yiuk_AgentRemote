package core

import (
	"errors"
	"strings"
	"testing"

	"agentremote/internal/platform/session"
)

// 过期协议错误必须明确提示操作者重新申请会话，而不是只给一句“会话已过期”。
func TestSessionExpiredProtocolErrorHintsRequestConnection(t *testing.T) {
	var service Service
	err := service.sessionProtocolError(session.ErrExpired)
	var pe *protocolError
	if !errors.As(err, &pe) {
		t.Fatalf("sessionProtocolError(ErrExpired) = %T, want *protocolError", err)
	}
	if pe.code != "SESSION_EXPIRED" {
		t.Fatalf("code = %q, want SESSION_EXPIRED", pe.code)
	}
	if !strings.Contains(pe.message, "request_connection") {
		t.Fatalf("message should hint request_connection, got %q", pe.message)
	}
}

// 其它会话错误保持既有错误码，且不能误带重申请提示。
func TestSessionProtocolErrorKeepsNonExpiredSemantics(t *testing.T) {
	var service Service
	cases := []struct {
		err  error
		code string
	}{
		{session.ErrNotFound, "SESSION_NOT_FOUND"},
		{session.ErrNotOwner, "PERMISSION_DENIED"},
		{session.ErrNoPermission, "PERMISSION_DENIED"},
		{session.ErrInvalidState, "INVALID_SESSION_STATE"},
		{session.ErrExpired, "SESSION_EXPIRED"},
	}
	for _, tc := range cases {
		err := service.sessionProtocolError(tc.err)
		var pe *protocolError
		if !errors.As(err, &pe) {
			t.Fatalf("%v: not a *protocolError, got %T", tc.err, err)
		}
		if pe.code != tc.code {
			t.Fatalf("%v: code = %q, want %q", tc.err, pe.code, tc.code)
		}
		if tc.err != session.ErrExpired && strings.Contains(pe.message, "request_connection") {
			t.Fatalf("%v: non-expired error must not carry the request_connection hint, got %q", tc.err, pe.message)
		}
	}
}
