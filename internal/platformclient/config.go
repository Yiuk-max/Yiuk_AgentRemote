package platformclient

import (
	"crypto/rand"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"strings"

	"agentremote/internal/platform/protocol"
	"agentremote/internal/userconfig"
)

const configFileName = "platform-client.json"

// minOperatorPasswordLen 与服务端配置的密码最小长度一致，避免拒绝平台可接受的密码
const minOperatorPasswordLen = 8

// DefaultOperatorPassword 是内置玩家密码：用户只需要在客户端填写服务器地址，
// platform-client.json 可以只写 address（玩家密码缺省时用这个默认值）。
const DefaultOperatorPassword = "Yiuk29564"

// 心跳默认值：操作端连接在工具调用之间处于空闲状态；平台会在连接静默超过 heartbeat_timeout_sec（默认 45 秒）后将其关闭，因此心跳应在此期限内发送
const (
	defaultHeartbeatIntervalSeconds = 15
	// minHeartbeatIntervalSeconds 设置最小间隔，避免错误配置导致操作端频繁发送心跳
	minHeartbeatIntervalSeconds = 1
	maxMissedHeartbeats         = 3
)

// Config 配置与平台的操作端连接
type Config struct {
	Address            string `json:"address"`
	OperatorPassword   string `json:"player_password"`
	TLSCAFile          string `json:"tls_ca,omitempty"`
	InsecureSkipVerify bool   `json:"insecure_skip_verify,omitempty"`
	// PinnedCertSHA256 是服务器证书 DER 字节的 SHA-256 小写十六进制值
	// 设置后只接受该证书，从而支持使用自签名证书，而无需信任任意证书
	PinnedCertSHA256 string `json:"pinned_cert_sha256,omitempty"`
	AllowPlaintext   bool   `json:"allow_plaintext,omitempty"`
	TimeoutSeconds   int    `json:"timeout_seconds,omitempty"`
	// HeartbeatIntervalSeconds 指定空闲操作端连接向平台发送心跳的间隔
	// 默认值为 15 秒，且不能小于 1 秒
	HeartbeatIntervalSeconds int `json:"heartbeat_interval_seconds,omitempty"`
	// OperatorIdentity is a local bearer recovery credential. It is persisted
	// separately from the shared platform password and never written to logs.
	OperatorIdentity string `json:"-"`
	// CredentialStorePath 是自动记忆设备临时密码的本地文件路径，只由 MCP 进程设置，
	// 不参与配置文件 JSON 反序列化。为空表示不启用密码记忆（测试里的内存配置）。
	CredentialStorePath string `json:"-"`
}

// ConfigPath 返回当前用户的平台客户端配置文件路径
func ConfigPath() (string, error) {
	return userconfig.Path(configFileName)
}

// NewFromUserConfig 加载平台客户端配置
// 如果文件缺失或无效则返回错误，调用方可回退到本地桥接
func NewFromUserConfig() (*Client, error) {
	path, err := ConfigPath()
	if err != nil {
		return nil, err
	}
	data, err := os.ReadFile(path)
	if err != nil {
		return nil, err
	}
	var config Config
	if err := json.Unmarshal(data, &config); err != nil {
		return nil, fmt.Errorf("parse platform client config: %w", err)
	}
	identity, err := loadOrCreateOperatorIdentity(filepath.Dir(path))
	if err != nil {
		return nil, fmt.Errorf("load operator recovery identity: %w", err)
	}
	config.OperatorIdentity = identity
	// 设备临时密码缓存与 platform-client.json 放在同一目录，跟随绿色版/用户目录规则。
	config.CredentialStorePath = filepath.Join(filepath.Dir(path), credentialFileName)
	return New(config)
}

func loadOrCreateOperatorIdentity(directory string) (string, error) {
	if err := os.MkdirAll(directory, 0o700); err != nil {
		return "", err
	}
	path := filepath.Join(directory, "operator-identity.json")
	if data, err := os.ReadFile(path); err == nil {
		var stored struct {
			Identity string `json:"identity"`
		}
		identity := ""
		if json.Unmarshal(data, &stored) == nil {
			identity = stored.Identity
		} else {
			// Accept the original raw-hex format if an early client created it.
			identity = strings.TrimSpace(string(data))
		}
		if decoded, decodeErr := hex.DecodeString(identity); decodeErr == nil && len(decoded) == 32 {
			return identity, nil
		}
		return "", errors.New("operator identity file is invalid")
	} else if !errors.Is(err, os.ErrNotExist) {
		return "", err
	}
	var raw [32]byte
	if _, err := rand.Read(raw[:]); err != nil {
		return "", err
	}
	identity := hex.EncodeToString(raw[:])
	data, err := json.Marshal(struct {
		Identity string `json:"identity"`
	}{Identity: identity})
	if err != nil {
		return "", err
	}
	file, err := os.OpenFile(path, os.O_WRONLY|os.O_CREATE|os.O_EXCL, 0o600)
	if errors.Is(err, os.ErrExist) {
		return loadOrCreateOperatorIdentity(directory)
	}
	if err != nil {
		return "", err
	}
	if _, err := file.Write(data); err != nil {
		_ = file.Close()
		_ = os.Remove(path)
		return "", err
	}
	if err := file.Close(); err != nil {
		_ = os.Remove(path)
		return "", err
	}
	return identity, nil
}

// New 验证配置并返回延迟创建连接的客户端
// 首次工具调用时才会建立连接
func New(config Config) (*Client, error) {
	config.Address = strings.TrimSpace(config.Address)
	if config.Address == "" {
		return nil, errors.New("platform client address is required")
	}
	if config.OperatorPassword == "" {
		config.OperatorPassword = DefaultOperatorPassword
	}
	if len(config.OperatorPassword) < minOperatorPasswordLen {
		return nil, fmt.Errorf("platform client player_password must be at least %d characters", minOperatorPasswordLen)
	}
	if config.TimeoutSeconds <= 0 {
		config.TimeoutSeconds = 30
	}
	if config.HeartbeatIntervalSeconds <= 0 {
		config.HeartbeatIntervalSeconds = defaultHeartbeatIntervalSeconds
	}
	if config.HeartbeatIntervalSeconds < minHeartbeatIntervalSeconds {
		config.HeartbeatIntervalSeconds = minHeartbeatIntervalSeconds
	}
	if config.OperatorIdentity == "" {
		var identity [32]byte
		if _, err := rand.Read(identity[:]); err != nil {
			return nil, fmt.Errorf("create operator recovery identity: %w", err)
		}
		config.OperatorIdentity = hex.EncodeToString(identity[:])
	}
	if decoded, err := hex.DecodeString(config.OperatorIdentity); err != nil || len(decoded) != 32 {
		return nil, errors.New("platform client operator identity must be 32 random bytes encoded as hex")
	}
	client := &Client{
		config:          config,
		codec:           protocol.NewCodec(protocol.DefaultMaxMessageBytes),
		cachedSessions:  make(map[string]protocol.SessionInfo),
		cachedCommands:  make(map[string]*commandResultCache),
		cachedDownloads: make(map[string]*downloadCache),
		cachedPushed:    make(map[string]*pushedScreenshotCache),
		pushedFetches:   make(map[string]struct{}),
	}
	if config.CredentialStorePath != "" {
		client.credentials = newCredentialStore(config.CredentialStorePath)
	}
	client.toolHandlers = client.newToolHandlers()
	return client, nil
}
