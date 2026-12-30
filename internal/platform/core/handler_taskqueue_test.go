package core

import (
	"testing"
	"time"

	"agentremote/internal/platform/protocol"
	"agentremote/internal/platform/task"
)

func TestQueuedTaskReportsQueuedAndExpiresCleanly(t *testing.T) {
	svc, link, _, opCaller := newTestServiceWithAutoApprove(t, true)
	svc.tasks = task.NewManager(1<<20, 1)

	reqFrame, err := svc.codec.Encode(protocol.Message{
		Version:      protocol.Version,
		BusinessType: protocol.BusinessAgentAssist,
		Type:         protocol.TypeRequestSession,
		DeviceID:     "123456789",
		Purpose:      "queue test",
	})
	if err != nil {
		t.Fatal(err)
	}
	if err := svc.Handle(opCaller, reqFrame); err != nil {
		t.Fatalf("request session: %v", err)
	}
	var sessionID string
	for _, msg := range link.messagesFor(opCaller.ConnectionID) {
		if msg.Type == protocol.TypeSessionCreated && msg.Session != nil {
			sessionID = msg.Session.SessionID
		}
	}
	if sessionID == "" {
		t.Fatal("expected session_id from session_created")
	}

	// 第 1 个任务占满 maxTasksPerSession=1。
	cmd1, _ := svc.codec.Encode(protocol.Message{
		Version:        protocol.Version,
		BusinessType:   protocol.BusinessAgentAssist,
		Type:           protocol.TypeExecuteCommand,
		SessionID:      sessionID,
		RequestID:      "req-running-1",
		Command:        "echo 1",
		TimeoutSeconds: 30,
	})
	if err := svc.Handle(opCaller, cmd1); err != nil {
		t.Fatalf("submit cmd1: %v", err)
	}

	// 第 2 个任务进入会话队列。
	cmd2, _ := svc.codec.Encode(protocol.Message{
		Version:        protocol.Version,
		BusinessType:   protocol.BusinessAgentAssist,
		Type:           protocol.TypeExecuteCommand,
		SessionID:      sessionID,
		RequestID:      "req-queued-2",
		Command:        "echo 2",
		TimeoutSeconds: 1,
	})
	if err := svc.Handle(opCaller, cmd2); err != nil {
		t.Fatalf("submit cmd2: %v", err)
	}

	// 排队期间查询 get_command_result 应返回 queued，而不是 TASK_NOT_FOUND。
	poll2, _ := svc.codec.Encode(protocol.Message{
		Version:       protocol.Version,
		BusinessType:  protocol.BusinessAgentAssist,
		Type:          protocol.TypeGetCommandResult,
		SessionID:     sessionID,
		RequestID:     "req-queued-2",
		CorrelationID: "poll-queued-2",
	})
	if err := svc.Handle(opCaller, poll2); err != nil {
		t.Fatalf("poll cmd2: %v", err)
	}
	foundQueued := false
	for _, msg := range link.messagesFor(opCaller.ConnectionID) {
		if msg.CorrelationID == "poll-queued-2" {
			if msg.Type != protocol.TypeCommandResult || msg.Status != string(task.StatusQueued) {
				t.Fatalf("expected queued command_result, got type=%s status=%s code=%s", msg.Type, msg.Status, msg.Code)
			}
			foundQueued = true
		}
	}
	if !foundQueued {
		t.Fatal("expected response for poll-queued-2")
	}

	// 把排队任务截止时间设为已过期并运行一次 janitor，验证超时通知且不会派发给设备。
	svc.taskQueueMu.Lock()
	svc.taskQueue[sessionID][0].deadline = time.Now().Add(-time.Second)
	svc.taskQueueMu.Unlock()

	svc.expireOperationsAndPruneDevices()

	if svc.hasQueuedTask(sessionID, "req-queued-2") {
		t.Fatal("expected expired queued task to be removed")
	}
	foundTimedOut := false
	for _, msg := range link.messagesFor(opCaller.ConnectionID) {
		if msg.Type == protocol.TypeCommandResult && msg.RequestID == "req-queued-2" && msg.Status == string(task.StatusTimedOut) {
			foundTimedOut = true
		}
	}
	if !foundTimedOut {
		t.Fatal("expected timed_out notification for expired queued task")
	}
}
