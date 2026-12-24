package platformclient

import (
	"encoding/json"
	"errors"
	"os"
	"path/filepath"
	"sync"

	"agentremote/internal/agenttools"
)

// credentialFileName 是 MCP 侧自动记忆设备临时密码的文件名，与 platform-client.json 同目录。
// 文件只保存设备码到最近一次已知临时密码的映射，权限 0600，不写日志。
const credentialFileName = "device-passwords.json"

// credentialFile 是 device-passwords.json 的磁盘格式。
type credentialFile struct {
	Devices map[string]string `json:"devices"`
}

// credentialStore 按设备码保存最近一次已知的临时密码。
// 设计目标：
//   - 批准后服务端返回的新密码自动落盘；
//   - 下次建连若调用方未显式提供临时密码，自动带上这里保存的密码；
//   - 密码失效（设备轮换）时由调用方清除并按无密码审批流程重试。
type credentialStore struct {
	mu      sync.Mutex
	path    string
	entries map[string]string
	loaded  bool
}

func newCredentialStore(path string) *credentialStore {
	return &credentialStore{path: path, entries: make(map[string]string)}
}

// loadLocked 懒加载磁盘内容。文件不存在或损坏都按“没有保存的密码”处理。
func (s *credentialStore) loadLocked() {
	if s.loaded {
		return
	}
	s.loaded = true
	data, err := os.ReadFile(s.path)
	if err != nil {
		return
	}
	var file credentialFile
	if err := json.Unmarshal(data, &file); err != nil {
		return
	}
	for deviceID, password := range file.Devices {
		if deviceID != "" && password != "" {
			s.entries[deviceID] = password
		}
	}
}

func (s *credentialStore) get(deviceID string) string {
	if s == nil || s.path == "" || deviceID == "" {
		return ""
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	s.loadLocked()
	return s.entries[deviceID]
}

func (s *credentialStore) set(deviceID, password string) error {
	if s == nil || s.path == "" || deviceID == "" || password == "" {
		return nil
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	s.loadLocked()
	if s.entries[deviceID] == password {
		return nil
	}
	s.entries[deviceID] = password
	return s.saveLocked()
}

func (s *credentialStore) remove(deviceID string) error {
	if s == nil || s.path == "" || deviceID == "" {
		return nil
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	s.loadLocked()
	if _, exists := s.entries[deviceID]; !exists {
		return nil
	}
	delete(s.entries, deviceID)
	return s.saveLocked()
}

// saveLocked 用临时文件 + 重命名原子写入，避免进程中断留下半截 JSON。
func (s *credentialStore) saveLocked() error {
	dir := filepath.Dir(s.path)
	if err := os.MkdirAll(dir, 0o700); err != nil {
		return err
	}
	data, err := json.MarshalIndent(credentialFile{Devices: s.entries}, "", "  ")
	if err != nil {
		return err
	}
	tmp, err := os.CreateTemp(dir, ".device-passwords-*.tmp")
	if err != nil {
		return err
	}
	tmpName := tmp.Name()
	cleanup := true
	defer func() {
		if cleanup {
			_ = os.Remove(tmpName)
		}
	}()
	_ = tmp.Chmod(0o600)
	if _, err := tmp.Write(data); err != nil {
		_ = tmp.Close()
		return err
	}
	if err := tmp.Close(); err != nil {
		return err
	}
	if err := os.Rename(tmpName, s.path); err != nil {
		return err
	}
	cleanup = false
	return nil
}

// storedTemporaryPassword 返回本地为该设备保存的临时密码，没有则返回空串。
func (c *Client) storedTemporaryPassword(deviceID string) string {
	return c.credentials.get(deviceID)
}

// storeTemporaryPassword 保存设备当前临时密码；只在值变化时写盘。
func (c *Client) storeTemporaryPassword(deviceID, password string) {
	if c.credentials == nil || deviceID == "" || password == "" {
		return
	}
	_ = c.credentials.set(deviceID, password)
}

// forgetTemporaryPassword 在密码被设备轮换/拒绝后清除旧记录。
func (c *Client) forgetTemporaryPassword(deviceID string) {
	if c.credentials == nil || deviceID == "" {
		return
	}
	_ = c.credentials.remove(deviceID)
}

// rememberTemporaryPasswordFromResult 从会话结果里提取设备返回的临时密码并落盘。
// 批准后的密码只会随会话状态响应或批准通知回到操作者手里。
func (c *Client) rememberTemporaryPasswordFromResult(result map[string]any) {
	password, _ := result["temporary_password"].(string)
	deviceID, _ := result["device_id"].(string)
	if password != "" && deviceID != "" {
		c.storeTemporaryPassword(deviceID, password)
	}
}

// isStaleTemporaryPasswordError 判断错误是否表示“提供的临时密码已不可用”。
// 这类错误可以清掉本地缓存并按无密码审批流程重试。
func isStaleTemporaryPasswordError(err error) bool {
	var toolErr *agenttools.Error
	if !errors.As(err, &toolErr) {
		return false
	}
	switch toolErr.Code {
	case "BAD_TEMPORARY_PASSWORD", "TEMPORARY_PASSWORD_EXPIRED", "TEMPORARY_PASSWORD_REVOKED":
		return true
	default:
		return false
	}
}
