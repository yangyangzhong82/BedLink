package main

import (
	"context"
	"flag"
	"fmt"
	"log/slog"
	"net"
	"net/http"
	"os"
	"os/signal"
	"path/filepath"
	"strings"
	"syscall"
	"time"

	"bedlink/server/internal/lobby"
	"bedlink/server/internal/turn"
)

func main() {
	var level slog.LevelVar
	logger := slog.New(slog.NewJSONHandler(os.Stderr, &slog.HandlerOptions{Level: &level}))
	if err := run(logger, &level); err != nil {
		logger.Error("server failed", "error", err)
		os.Exit(1)
	}
}

func run(logger *slog.Logger, level *slog.LevelVar) error {
	path := flag.String("config", "", "配置文件路径，默认使用程序旁的 bedlink-server.json")
	addr := flag.String("listen", "", "临时覆盖配置文件的 HTTP 监听地址")
	stun := flag.String("stun", "", "临时覆盖 STUN 列表，多个地址用逗号分隔")
	check := flag.Bool("healthcheck", false, "探测当前监听地址的 /healthz 后退出")
	flag.Parse()

	if *path == "" {
		exe, err := os.Executable()
		if err != nil {
			return fmt.Errorf("无法确定程序目录，请用 -config 指定配置文件：%w", err)
		}
		*path = filepath.Join(filepath.Dir(exe), "bedlink-server.json")
	}
	cfg, err := loadConfig(*path, !*check, logger)
	if err != nil {
		return fmt.Errorf("无法加载服务端配置 %s：%w", *path, err)
	}
	flag.Visit(func(f *flag.Flag) {
		switch f.Name {
		case "listen":
			cfg.Listen = *addr
		case "stun":
			cfg.StunServers = strings.Split(*stun, ",")
		}
	})
	if strings.TrimSpace(cfg.Listen) == "" {
		return fmt.Errorf("listen 不能为空，例如 127.0.0.1:8080")
	}
	if err := level.UnmarshalText([]byte(cfg.LogLevel)); err != nil {
		return fmt.Errorf("logLevel 配置无效：%w", err)
	}
	if *check {
		return checkHealth(cfg.Listen)
	}
	var servers []string
	for _, item := range cfg.StunServers {
		if url := strings.TrimSpace(item); url != "" {
			servers = append(servers, url)
		}
	}
	if cfg.EmbeddedTURN != nil && cfg.EmbeddedTURN.Enabled {
		if len(cfg.TURN.URLs) != 0 || cfg.TURN.StaticAuthSecret != "" {
			return fmt.Errorf("内置 TURN 与外部 TURN 不能同时启用，请清空 turn.urls 和 turn.staticAuthSecret")
		}
		relay, local, err := turn.StartEmbedded(*cfg.EmbeddedTURN, *path, logger)
		if err != nil {
			return fmt.Errorf("无法启动内置 TURN：%w", err)
		}
		defer relay.Close()
		cfg.TURN.URLs = local.URLs
		cfg.TURN.StaticAuthSecret = local.StaticAuthSecret
	}
	issuer, err := turn.NewCredentialIssuer(cfg.TURN)
	if err != nil {
		return fmt.Errorf("TURN 配置无效：%w", err)
	}
	hub, err := lobby.NewWithOptions(servers, issuer, lobby.Options{
		AllowedOrigins: cfg.AllowedOrigins,
		Logger:         logger,
	})
	if err != nil {
		return err
	}
	mux := http.NewServeMux()
	mux.Handle("GET /ws", hub)
	registerMonitoring(mux, hub, cfg.EnableMetrics)
	server := &http.Server{
		Addr:              cfg.Listen,
		Handler:           mux,
		ReadHeaderTimeout: 5 * time.Second,
		ErrorLog:          slog.NewLogLogger(logger.Handler(), slog.LevelError),
	}

	signals := make(chan os.Signal, 1)
	signal.Notify(signals, os.Interrupt, syscall.SIGTERM)
	defer signal.Stop(signals)
	listener, err := net.Listen("tcp", cfg.Listen)
	if err != nil {
		return fmt.Errorf("无法监听 %s：%w", cfg.Listen, err)
	}
	logger.Info("server listening", "addr", listener.Addr().String(), "config_path", *path, "metrics_enabled", cfg.EnableMetrics)
	serveResult := make(chan error, 1)
	go func() { serveResult <- server.Serve(listener) }()

	var serveErr error
	select {
	case serveErr = <-serveResult:
		logger.Warn("http listener stopped", "error", serveErr)
	case sig := <-signals:
		signal.Stop(signals)
		logger.Info("shutdown started", "signal", sig.String())
	}

	ctx, cancel := context.WithTimeout(context.Background(), 10*time.Second)
	defer cancel()
	connectionsDone := hub.Shutdown()
	if err := server.Shutdown(ctx); err != nil {
		return fmt.Errorf("HTTP 停机失败：%w", err)
	}
	select {
	case <-connectionsDone:
		logger.Info("shutdown completed")
		return serveErr
	case <-ctx.Done():
		return fmt.Errorf("等待 WebSocket 连接清理超时：%w", ctx.Err())
	}
}
