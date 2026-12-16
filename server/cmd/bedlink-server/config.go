package main

import (
	"bytes"
	"encoding/json"
	"errors"
	"fmt"
	"log/slog"
	"os"
	"path/filepath"

	"bedlink/server/internal/turn"
)

type config struct {
	Listen         string               `json:"listen"`
	StunServers    []string             `json:"stunServers"`
	AllowedOrigins []string             `json:"allowedOrigins"`
	LogLevel       string               `json:"logLevel"`
	EnableMetrics  bool                 `json:"enableMetrics"`
	TURN           turn.Config          `json:"turn"`
	EmbeddedTURN   *turn.EmbeddedConfig `json:"embeddedTurn,omitempty"`
}

func embeddedTemplate() *turn.EmbeddedConfig {
	return &turn.EmbeddedConfig{
		ListenPort:              32030,
		RelayPorts:              []uint16{32031, 32032},
		MaxAllocations:          turn.DefaultMaxAllocations,
		MaxSessionAllocations:   turn.DefaultMaxSessionAllocations,
		MaxBandwidthMbps:        25,
		MaxSessionBandwidthMbps: 5,
	}
}

func loadConfig(path string, upgrade bool, logger *slog.Logger) (config, error) {
	cfg := config{
		Listen:         "127.0.0.1:8080",
		StunServers:    []string{"stun:stun.cloudflare.com:3478"},
		AllowedOrigins: []string{},
		LogLevel:       "info",
		TURN:           turn.Config{URLs: []string{}, TTLSec: 600},
	}
	data, err := os.ReadFile(path)
	if errors.Is(err, os.ErrNotExist) {
		cfg.EmbeddedTURN = embeddedTemplate()
		data, err = json.MarshalIndent(cfg, "", "    ")
		if err != nil {
			return cfg, err
		}
		file, err := os.OpenFile(path, os.O_CREATE|os.O_EXCL|os.O_WRONLY, 0644)
		if err != nil {
			return cfg, err
		}
		_, err = file.Write(append(data, '\n'))
		closeErr := file.Close()
		if err != nil {
			return cfg, err
		}
		return cfg, closeErr
	}
	if err != nil {
		return cfg, err
	}
	// Windows 文本编辑器可能保存 UTF-8 BOM。
	data = bytes.TrimSpace(bytes.TrimPrefix(data, []byte{0xef, 0xbb, 0xbf}))
	if len(data) == 0 || data[0] != '{' || !json.Valid(data) {
		return cfg, fmt.Errorf("需要一个有效的 JSON 对象")
	}
	decoder := json.NewDecoder(bytes.NewReader(data))
	decoder.DisallowUnknownFields()
	if err := decoder.Decode(&cfg); err != nil {
		return cfg, err
	}
	if upgrade {
		if err := completeEmbeddedConfig(path, data, cfg); err != nil {
			logger.Warn("无法补全 embeddedTurn 配置，继续使用现有配置", "error", err)
		}
	}
	return cfg, nil
}

// 仅补全缺失的配置，命令行覆盖值不写回磁盘。
func completeEmbeddedConfig(path string, data []byte, cfg config) error {
	var fields struct {
		Embedded map[string]json.RawMessage `json:"embeddedTurn"`
	}
	if err := json.Unmarshal(data, &fields); err != nil {
		return err
	}
	if cfg.EmbeddedTURN == nil {
		cfg.EmbeddedTURN = embeddedTemplate()
	} else {
		// 没有配置过的监听端口只用于关闭状态下的示例，不能替已启用的服务猜测映射。
		c := *cfg.EmbeddedTURN
		defaults := embeddedTemplate()
		if !c.Enabled {
			if fields.Embedded["listenPort"] == nil {
				c.ListenPort = defaults.ListenPort
			}
			if !c.SinglePort && fields.Embedded["relayPorts"] == nil {
				c.RelayPorts = defaults.RelayPorts
			}
		}
		if fields.Embedded["maxAllocations"] == nil {
			c.MaxAllocations = defaults.MaxAllocations
		}
		if fields.Embedded["maxSessionAllocations"] == nil {
			c.MaxSessionAllocations = defaults.MaxSessionAllocations
			if c.MaxAllocations > 0 {
				c.MaxSessionAllocations = min(c.MaxSessionAllocations, c.MaxAllocations)
			}
		}
		if fields.Embedded["maxBandwidthMbps"] == nil {
			c.MaxBandwidthMbps = defaults.MaxBandwidthMbps
		}
		if fields.Embedded["maxSessionBandwidthMbps"] == nil {
			c.MaxSessionBandwidthMbps = defaults.MaxSessionBandwidthMbps
			if c.MaxBandwidthMbps > 0 {
				c.MaxSessionBandwidthMbps = min(c.MaxSessionBandwidthMbps, c.MaxBandwidthMbps)
			}
		}
		cfg.EmbeddedTURN = &c
	}
	for _, key := range []string{
		"enabled", "publicHost", "listenPort", "singlePort", "relayPorts", "tcp",
		"maxAllocations", "maxSessionAllocations", "maxBandwidthMbps", "maxSessionBandwidthMbps",
	} {
		// nil 不会写入 JSON，不能仅因该字段缺失而反复重写配置。
		if key == "relayPorts" && cfg.EmbeddedTURN.RelayPorts == nil {
			continue
		}
		if fields.Embedded[key] == nil {
			return replaceConfig(path, cfg)
		}
	}
	return nil
}

func replaceConfig(path string, cfg config) error {
	info, err := os.Lstat(path)
	if err != nil {
		return err
	}
	if !info.Mode().IsRegular() || info.Mode().Perm()&0222 == 0 {
		return errors.New("跳过只读或非普通配置文件")
	}
	data, err := json.MarshalIndent(cfg, "", "    ")
	if err != nil {
		return err
	}
	file, err := os.CreateTemp(filepath.Dir(path), ".bedlink-*.tmp")
	if err != nil {
		return err
	}
	defer os.Remove(file.Name())
	_, writeErr := file.Write(append(data, '\n'))
	if err := errors.Join(writeErr, file.Close()); err != nil {
		return err
	}
	if err := os.Chmod(file.Name(), info.Mode().Perm()); err != nil {
		return err
	}
	return os.Rename(file.Name(), path)
}
