package localbridge

import (
	"context"
	"encoding/base64"
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"testing"
)

func TestLocalPushedScreenshotValidatesChecksumAndSize(t *testing.T) {
	data := []byte("local-pushed-jpeg")
	payload := map[string]any{
		"screenshot": map[string]any{
			"frame_id": "abcdef012345", "sequence": 1, "format": "jpeg",
			"width": 100, "height": 80, "screen_width": 100, "screen_height": 80,
			"size_bytes": len(data),
			"sha256":     "0000000000000000000000000000000000000000000000000000000000000000",
		},
		"data": base64.StdEncoding.EncodeToString(data),
	}
	server := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if r.URL.Path != "/pushed-screenshot/fetch" {
			t.Errorf("unexpected path %s", r.URL.Path)
		}
		if r.Header.Get("Authorization") != "Bearer "+testToken {
			t.Errorf("missing bearer token")
		}
		_ = json.NewEncoder(w).Encode(map[string]any{"ok": true, "code": "OK", "data": payload})
	}))
	defer server.Close()
	client := New(Config{URL: server.URL, Token: testToken})
	if _, _, err := client.FetchPushedScreenshot(context.Background(), "s1"); err == nil {
		t.Fatal("checksum mismatch must be rejected")
	} else if toolErr, ok := err.(interface{ Error() string }); !ok || toolErr == nil {
		t.Fatalf("unexpected error: %v", err)
	}

	// 大小不符同样拒绝。
	payload["screenshot"].(map[string]any)["size_bytes"] = len(data) + 1
	if _, _, err := client.FetchPushedScreenshot(context.Background(), "s1"); err == nil {
		t.Fatal("size mismatch must be rejected")
	}
}
