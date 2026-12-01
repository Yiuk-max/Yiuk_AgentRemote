package core

import (
	"errors"
	"strings"
	"testing"

	"agentremote/internal/platform/session"
)

// fakeLink 是一个只回答 Alive 的 Link，用来验证孤儿会话的映射分支。
type fakeLink struct {
	alive map[string]bool
}

func (f fakeLink) Deliver(string, []byte) error { return nil }
func (f fakeLink) Alive(id string) bool         { return f.alive[id] }

func TestSessionProtocolErrorOrphanedMapping(t *testing.T) {
	cases := []struct {
		name     string
		err      error
		alive    map[string]bool
		wantCode string
	}{
		{
			name:     "orphaned: live session with offline owner",
			err:      &session.NotOwnerError{SessionID: "s", OwnerConnectionID: "old", LiveSession: true},
			alive:    map[string]bool{"old": false},
			wantCode: "SESSION_ORPHANED",
		},
		{
			name:     "cross-operator: live session with online owner",
			err:      &session.NotOwnerError{SessionID: "s", OwnerConnectionID: "old", LiveSession: true},
			alive:    map[string]bool{"old": true},
			wantCode: "PERMISSION_DENIED",
		},
		{
			name:     "terminal session is not orphaned",
			err:      &session.NotOwnerError{SessionID: "s", OwnerConnectionID: "old", LiveSession: false},
			alive:    map[string]bool{"old": false},
			wantCode: "PERMISSION_DENIED",
		},
		{
			name:     "plain ErrNotOwner stays PERMISSION_DENIED",
			err:      session.ErrNotOwner,
			alive:    map[string]bool{"old": false},
			wantCode: "PERMISSION_DENIED",
		},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			service := Service{link: fakeLink{alive: tc.alive}}
			var pe *protocolError
			if !errors.As(service.sessionProtocolError(tc.err), &pe) {
				t.Fatalf("not a *protocolError: %v", tc.err)
			}
			if pe.code != tc.wantCode {
				t.Fatalf("code = %q, want %q", pe.code, tc.wantCode)
			}
			if tc.wantCode == "SESSION_ORPHANED" && !strings.Contains(pe.message, "request_connection") {
				t.Fatalf("SESSION_ORPHANED must hint request_connection: %q", pe.message)
			}
		})
	}
}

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
