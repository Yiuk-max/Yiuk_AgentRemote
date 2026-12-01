package core

import (
	"errors"
	"strings"
	"testing"

	"agentremote/internal/platform/session"
)

// 会话错误码映射表：只有 ErrExpired 映射为 SESSION_EXPIRED 且提示 request_connection，
// 其它错误保持既有错误码且不带重申请提示。
func TestSessionProtocolErrorMapping(t *testing.T) {
	var service Service
	cases := []struct {
		err  error
		code string
		hint bool // message 是否必须提示 request_connection
	}{
		{session.ErrNotFound, "SESSION_NOT_FOUND", false},
		{session.ErrNotOwner, "PERMISSION_DENIED", false},
		{session.ErrNoPermission, "PERMISSION_DENIED", false},
		{session.ErrInvalidState, "INVALID_SESSION_STATE", false},
		{session.ErrExpired, "SESSION_EXPIRED", true},
	}
	for _, tc := range cases {
		var pe *protocolError
		if !errors.As(service.sessionProtocolError(tc.err), &pe) {
			t.Fatalf("%v: not a *protocolError", tc.err)
		}
		if pe.code != tc.code {
			t.Fatalf("%v: code = %q, want %q", tc.err, pe.code, tc.code)
		}
		if got := strings.Contains(pe.message, "request_connection"); got != tc.hint {
			t.Fatalf("%v: request_connection hint = %v, want %v (message %q)", tc.err, got, tc.hint, pe.message)
		}
	}
}
