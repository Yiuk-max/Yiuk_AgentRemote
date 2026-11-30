package userconfig

import (
	"os"
	"path/filepath"
	"runtime"
	"testing"
)

// 绿色版优先：程序目录 data\ 里的文件先被找到；旧位置仍然可读，保证升级后
// 还能拿到原来的设备身份。旧位置在 Windows 上是 %LOCALAPPDATA%（其次 %APPDATA%），
// 在其它平台上由 os.UserConfigDir() 决定，目录结构相同，所以同一个用例在
// Linux CI 与本机 Windows 上结论一致。
func TestPathPrefersProgramDataThenLegacyLocations(t *testing.T) {
	legacyRoot := t.TempDir()
	roamingRoot := t.TempDir()
	t.Setenv("XDG_CONFIG_HOME", legacyRoot) // 非 Windows：os.UserConfigDir
	t.Setenv("LOCALAPPDATA", legacyRoot)    // Windows：第一档旧位置
	t.Setenv("APPDATA", roamingRoot)        // Windows：第二档旧位置
	legacyPath := filepath.Join(legacyRoot, "Yiuk", "DeviceAssist", "platform-client.json")

	// 测试二进制的 data\ 会跨次残留，先清掉，否则断言测的是上一次的文件。
	portablePath := ""
	if root := ProgramDataRoot(); root != "" {
		portablePath = filepath.Join(root, "platform-client.json")
		_ = os.Remove(portablePath)
		t.Cleanup(func() { _ = os.Remove(portablePath) })
	}

	// 什么都不存在时，第一个候选就是新写入的落点：程序目录 → 旧位置。
	wantFirst := portablePath
	if wantFirst == "" {
		wantFirst = legacyPath
	}
	if first := Candidates("platform-client.json"); len(first) == 0 || first[0] != wantFirst {
		t.Fatalf("first candidate = %v, want %q", first, wantFirst)
	}

	writeFile(t, legacyPath)
	if got, err := Path("platform-client.json"); err != nil || got != legacyPath {
		t.Fatalf("legacy path should be readable: %q %v", got, err)
	}

	// %APPDATA% 是更靠后的一档：只在 LOCALAPPDATA 没有文件时才轮到它。
	if runtime.GOOS == "windows" {
		roamingPath := filepath.Join(roamingRoot, "Yiuk", "DeviceAssist", "platform-client.json")
		_ = os.Remove(legacyPath)
		writeFile(t, roamingPath)
		if got, err := Path("platform-client.json"); err != nil || got != roamingPath {
			t.Fatalf("legacy roaming path should be readable: %q %v", got, err)
		}
		writeFile(t, legacyPath)
	}

	if portablePath != "" {
		writeFile(t, portablePath)
		if got, err := Path("platform-client.json"); err != nil || got != portablePath {
			t.Fatalf("program data path should win over legacy locations: %q %v", got, err)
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
