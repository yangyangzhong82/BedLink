package main

import (
	"bytes"
	"encoding/json"
	"errors"
	"fmt"
	"os"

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

func loadConfig(path string) (config, error) {
	cfg := config{
		Listen:         "127.0.0.1:8080",
		StunServers:    []string{"stun:stun.cloudflare.com:3478"},
		AllowedOrigins: []string{},
		LogLevel:       "info",
		TURN:           turn.Config{URLs: []string{}, TTLSec: 600},
	}
	data, err := os.ReadFile(path)
	if errors.Is(err, os.ErrNotExist) {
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
	return cfg, nil
}
