package turn

import (
	"crypto/hmac"
	"crypto/sha1"
	"encoding/base64"
	"fmt"
	"strings"
	"time"
)

type Config struct {
	URLs             []string `json:"urls"`
	StaticAuthSecret string   `json:"staticAuthSecret"`
	TTLSec           int      `json:"ttlSec"`
}

type ICEServer struct {
	URLs       []string `json:"urls"`
	Username   string   `json:"username,omitempty"`
	Credential string   `json:"credential,omitempty"`
}

type CredentialIssuer struct {
	urls   []string
	secret []byte
	ttl    time.Duration
}

// 未配置地址和密钥时禁用 TURN，保留原有的 STUN 部署方式。
func NewCredentialIssuer(cfg Config) (*CredentialIssuer, error) {
	if len(cfg.URLs) == 0 && cfg.StaticAuthSecret == "" {
		return nil, nil
	}
	if len(cfg.URLs) == 0 || strings.TrimSpace(cfg.StaticAuthSecret) == "" {
		return nil, fmt.Errorf("TURN 必须同时配置 urls 和 staticAuthSecret")
	}
	if strings.TrimSpace(cfg.StaticAuthSecret) == "REPLACE_WITH_YOUR_RANDOM_SECRET" {
		return nil, fmt.Errorf("请将 TURN 示例密钥替换为随机共享密钥")
	}
	for _, uri := range cfg.URLs {
		if !strings.HasPrefix(uri, "turn:") && !strings.HasPrefix(uri, "turns:") {
			return nil, fmt.Errorf("TURN 地址必须以 turn: 或 turns: 开头：%q", uri)
		}
	}
	if cfg.TTLSec == 0 {
		cfg.TTLSec = 600
	}
	if cfg.TTLSec < 1 || cfg.TTLSec > 86400 {
		return nil, fmt.Errorf("TURN ttlSec 必须在 1 到 86400 秒之间")
	}
	return &CredentialIssuer{urls: cfg.URLs, secret: []byte(cfg.StaticAuthSecret), ttl: time.Duration(cfg.TTLSec) * time.Second}, nil
}

func (i *CredentialIssuer) Issue(sessionID string, now time.Time) (ICEServer, time.Time) {
	expires := now.Add(i.ttl).Truncate(time.Second)
	username := fmt.Sprintf("%d:%s", expires.Unix(), sessionID)
	mac := hmac.New(sha1.New, i.secret)
	mac.Write([]byte(username))
	return ICEServer{
		URLs: i.urls, Username: username, Credential: base64.StdEncoding.EncodeToString(mac.Sum(nil)),
	}, expires.Add(-min(i.ttl/10, 30*time.Second))
}
