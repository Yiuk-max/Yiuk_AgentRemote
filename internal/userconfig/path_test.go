package userconfig

import (
	"os"
	"path/filepath"
	"testing"
)

// 绿色版优先：程序目录 data\ 里的文件先被找到；目录不可写时才回退用户目录。
func TestPathPrefersProgramDataThenUserFallback(t *testing.T) {
	fallbackRoot := t.TempDir()
	t.Setenv("XDG_CONFIG_HOME", fallbackRoot)
	t.Setenv("LOCALAPPDATA", fallbackRoot)
	fallbackPath := filepath.Join(fallbackRoot, "Yiuk", "DeviceAssist", "platform-client.json")

	// 测试二进制的 data\ 会跨次残留，先清掉，否则断言测的是上一次的文件。
	portablePath := ""
	if root := ProgramDataRoot(); root != "" {
		portablePath = filepath.Join(root, "platform-client.json")
		_ = os.Remove(portablePath)
		t.Cleanup(func() { _ = os.Remove(portablePath) })
	}

	wantFirst := portablePath
	if wantFirst == "" {
		wantFirst = fallbackPath
	}
	if first := Candidates("platform-client.json"); len(first) == 0 || first[0] != wantFirst {
		t.Fatalf("first candidate = %v, want %q", first, wantFirst)
	}

	writeFile(t, fallbackPath)
	if got, err := Path("platform-client.json"); err != nil || got != fallbackPath {
		t.Fatalf("fallback path should be readable: %q %v", got, err)
	}

	if portablePath != "" {
		writeFile(t, portablePath)
		if got, err := Path("platform-client.json"); err != nil || got != portablePath {
			t.Fatalf("program data path should win over fallback: %q %v", got, err)
		}
	}
}

func writeFile(t *testing.T, path string) {
	t.Helper()
	if err := os.MkdirAll(filepath.Dir(path), 0o700); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(path, []byte("{}"), 0o600); err != nil {
		t.Fatal(err)
	}
}
