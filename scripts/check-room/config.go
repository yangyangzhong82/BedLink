package main

import (
	"bufio"
	"encoding/json"
	"errors"
	"fmt"
	"net/url"
	"os"
	"path/filepath"
	"strings"
)

type config struct {
	URL                string `json:"url"`
	RoomID             string `json:"roomId,omitempty"`
	Mode               string `json:"mode,omitempty"`
	ConnectionStrategy string `json:"connectionStrategy,omitempty"`
	HostGamertag       string `json:"hostGamertag,omitempty"`
}

func loadConfig(overrideURL string, interactive bool, input *bufio.Scanner) (config, error) {
	exe, err := os.Executable()
	if err != nil {
		return config{}, err
	}
	path := filepath.Join(filepath.Dir(exe), "check-room.json")
	data, err := os.ReadFile(path)
	firstRun := errors.Is(err, os.ErrNotExist)
	cfg := config{URL: localURL}
	switch {
	case firstRun && interactive:
		fmt.Printf("请输入游戏里的大厅地址，直接回车使用 %s\n> ", localURL)
		if !input.Scan() {
			return config{}, errors.New("未输入大厅地址")
		}
		if value := strings.TrimSpace(input.Text()); value != "" {
			cfg.URL = value
		}
	case !firstRun:
		if err != nil {
			return config{}, err
		}
		if err := json.Unmarshal(data, &cfg); err != nil {
			return config{}, fmt.Errorf("解析 %s 失败，%w", path, err)
		}
	}
	if overrideURL != "" {
		cfg.URL = overrideURL
	}
	cfg.URL = strings.TrimSpace(cfg.URL)
	u, err := url.Parse(cfg.URL)
	if err != nil || u.Hostname() == "" || (u.Scheme != "ws" && u.Scheme != "wss") {
		return config{}, fmt.Errorf("大厅地址无效，请在 %s 或 -url 中填写 ws:// 或 wss:// 地址", path)
	}
	if firstRun {
		data, err := json.MarshalIndent(cfg, "", "  ")
		if err == nil {
			err = os.WriteFile(path, append(data, '\n'), 0600)
		}
		if err != nil {
			fmt.Fprintln(os.Stderr, "[提示] 未能保存大厅地址：", err)
		} else {
			fmt.Println("大厅地址已保存至", path)
		}
	}
	return cfg, nil
}

func connectionStrategy(value string) (relay, direct bool, err error) {
	switch strings.ToLower(strings.TrimSpace(value)) {
	case "", "auto":
		return false, false, nil
	case "directonly":
		return false, true, nil
	case "relayonly":
		return true, false, nil
	default:
		return false, false, fmt.Errorf("connectionStrategy 无效，支持 auto、directOnly、relayOnly")
	}
}
