package agenttools

import (
	"context"
	"encoding/json"
	"testing"
)

func TestFindImageForwardsAndMaps(t *testing.T) {
	backend := nativeBackendWithImage(t)
	var forwarded map[string]any
	backend.nativeImpl = func(_ string, operation string, arguments json.RawMessage) (json.RawMessage, error) {
		if operation != nativeFindImageOperation {
			t.Fatalf("unexpected operation %q", operation)
		}
		if err := json.Unmarshal(arguments, &forwarded); err != nil {
			t.Fatalf("arguments are not JSON: %v", err)
		}
		return json.RawMessage(`{"template_name":"save-button","template_id":"0123456789ab",` +
			`"source":"opencv","matches":[{"bbox":[10,20,60,70],"center":[35,45],"score":0.96,` +
			`"source":"opencv","scale":1.25}],"screenshot_id":"abcdefabcdef"}`), nil
	}
	response := NewCore(backend).Call(context.Background(), FindImage,
		json.RawMessage(`{"session_id":"s","template_name":"save-button","region":[0,0,640,480]}`))
	if !response.OK {
		t.Fatalf("find_image failed: %#v", response)
	}
	if forwarded["template_name"] != "save-button" {
		t.Fatalf("template_name not forwarded: %#v", forwarded)
	}
	data, _ := response.Data.(map[string]any)
	if data["session_id"] != "s" || data["template_name"] != "save-button" ||
		data["template_id"] != "0123456789ab" {
		t.Fatalf("find_image result wrong: %#v", data)
	}
}

func TestFindImageRequiresNativeChannel(t *testing.T) {
	backend := nativeBackendWithImage(t)
	backend.nativeImpl = func(string, string, json.RawMessage) (json.RawMessage, error) {
		return nil, &Error{Code: "UNSUPPORTED_CLIENT", Message: "old client"}
	}
	response := NewCore(backend).Call(context.Background(), FindImage,
		json.RawMessage(`{"session_id":"s","template_name":"save-button"}`))
	if response.OK || response.Code != "UNSUPPORTED_CLIENT" {
		t.Fatalf("got %#v, want UNSUPPORTED_CLIENT", response)
	}
	if backend.commands != 0 {
		t.Fatal("find_image must not fall back to scripts")
	}
}

func TestFindImageSchema(t *testing.T) {
	for _, input := range []string{
		`{"session_id":"s","template_name":"save-button"}`,
		`{"session_id":"s","template_name":"save-button","region":[0,0,640,480]}`,
	} {
		if err := validateInput(json.RawMessage(input), FindImage); err != nil {
			t.Fatalf("accepted find_image input rejected: %v: %s", err, input)
		}
	}
	for _, input := range []string{
		`{"session_id":"s"}`,
		`{"session_id":"s","template_name":"  "}`,
		`{"session_id":"s","template_name":"save-button","region":[0,0,640]}`,
	} {
		if err := validateInput(json.RawMessage(input), FindImage); err == nil {
			t.Fatalf("rejected find_image input accepted: %s", input)
		}
	}
}
