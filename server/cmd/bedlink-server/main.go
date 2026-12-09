package main

import (
	"flag"
	"log"
	"net/http"
	"strings"
	"time"

	"bedlink/server/internal/lobby"
)

func main() {
	addr := flag.String("listen", "127.0.0.1:8080", "HTTP 监听地址")
	stun := flag.String("stun", "stun:stun.cloudflare.com:3478", "公共 STUN 地址，多个用逗号分隔")
	flag.Parse()

	servers := []string{}
	for _, item := range strings.Split(*stun, ",") {
		if url := strings.TrimSpace(item); url != "" {
			servers = append(servers, url)
		}
	}
	mux := http.NewServeMux()
	mux.Handle("GET /ws", lobby.New(servers))
	server := &http.Server{Addr: *addr, Handler: mux, ReadHeaderTimeout: 5 * time.Second}
	log.Printf("BedLink 大厅正在监听 %s/ws", *addr)
	log.Fatal(server.ListenAndServe())
}
