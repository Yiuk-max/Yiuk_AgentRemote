package platformclient

import (
	"crypto/sha256"
	"encoding/hex"
	"strings"
	"testing"
)

func TestCertPinVerifierAcceptsOnlyThePinnedCertificate(t *testing.T) {
	der := []byte("test-certificate-der-bytes")
	sum := sha256.Sum256(der)
	pin := hex.EncodeToString(sum[:])

	if err := certPinVerifier(pin)([][]byte{der}, nil); err != nil {
		t.Fatalf("matching certificate was rejected: %v", err)
	}
	if err := certPinVerifier(strings.ToUpper(pin))([][]byte{der}, nil); err == nil {
		t.Fatal("verifier must reject an uppercase pin instead of matching loosely")
	}
	other := sha256.Sum256([]byte("another-certificate"))
	if err := certPinVerifier(hex.EncodeToString(other[:]))([][]byte{der}, nil); err == nil {
		t.Fatal("mismatched fingerprint must be rejected")
	} else if !strings.Contains(err.Error(), pin) {
		t.Fatalf("mismatch error should include the observed fingerprint, got %v", err)
	}
	if err := certPinVerifier(pin)(nil, nil); err == nil {
		t.Fatal("missing peer certificate must be rejected")
	}
}

func TestNewAcceptsPasswordLengthThePlatformAllows(t *testing.T) {
	// 服务端接受至少 8 个字符的玩家密码；客户端不能设置得更严格，否则有效部署会报 NOT_CONFIGURED
	if _, err := New(Config{Address: "127.0.0.1:25664", OperatorPassword: "Yiuk29564"}); err != nil {
		t.Fatalf("8-character password rejected: %v", err)
	}
	if _, err := New(Config{Address: "127.0.0.1:25664", OperatorPassword: "short"}); err == nil {
		t.Fatal("password below the platform floor must be rejected")
	}
}

func TestNewFallsBackToDefaultPlayerPassword(t *testing.T) {
	// 客户端设置只填服务器地址：platform-client.json 可以没有 player_password 字段。
	client, err := New(Config{Address: "103.185.248.64:29564"})
	if err != nil {
		t.Fatalf("config with only address rejected: %v", err)
	}
	if client.config.OperatorPassword != DefaultOperatorPassword {
		t.Fatalf("password = %q, want the built-in default", client.config.OperatorPassword)
	}
}
