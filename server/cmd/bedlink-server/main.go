package main

import (
	"flag"
	"log"
	"net"
	"net/http"
	"os"
	"path/filepath"
	"strings"
	"time"

	"bedlink/server/internal/lobby"
	"bedlink/server/internal/turn"
)

func main() {
	path := flag.String("config", "", "配置文件路径，默认使用程序旁的 bedlink-server.json")
	addr := flag.String("listen", "", "临时覆盖配置文件的 HTTP 监听地址")
	stun := flag.String("stun", "", "临时覆盖 STUN 列表，多个地址用逗号分隔")
	flag.Parse()

	if *path == "" {
		exe, err := os.Executable()
		if err != nil {
			log.Fatalf("无法确定程序目录，请用 -config 指定配置文件：%v", err)
		}
		*path = filepath.Join(filepath.Dir(exe), "bedlink-server.json")
	}
	cfg, err := loadConfig(*path)
	if err != nil {
		log.Fatalf("无法加载服务端配置 %s：%v", *path, err)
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
		log.Fatal("listen 不能为空，例如 127.0.0.1:8080")
	}
	var servers []string
	for _, item := range cfg.StunServers {
		if url := strings.TrimSpace(item); url != "" {
			servers = append(servers, url)
		}
	}
	mux := http.NewServeMux()
	issuer, err := turn.NewCredentialIssuer(cfg.TURN)
	if err != nil {
		log.Fatalf("TURN 配置无效：%v", err)
	}
	mux.Handle("GET /ws", lobby.NewWithTURN(servers, issuer))
	server := &http.Server{Addr: cfg.Listen, Handler: mux, ReadHeaderTimeout: 5 * time.Second}
	listener, err := net.Listen("tcp", cfg.Listen)
	if err != nil {
		log.Fatalf("无法监听 %s：%v", cfg.Listen, err)
	}
	log.Printf("BedLink 大厅已启动，监听 %s，WebSocket 路径 /ws，配置文件 %s", listener.Addr(), *path)
	log.Fatal(server.Serve(listener))
}
