# 大厅与 coturn 部署

本目录提供面向 Linux 服务器的 Docker Compose 模板（使用 `host` 网络模式）。

## 快速部署

1. 将 `bedlink-server.example.json` 复制为同目录的 `bedlink-server.json`。
2. 将 `bedlink-server.json` 和 `turnserver.conf` 中的 `turn.example.org` 改为你的 TURN 节点域名，并解析到节点公网 IP。
3. 生成随机共享密钥（如 `openssl rand -hex 32`），替换两处 `REPLACE_WITH_YOUR_RANDOM_SECRET` 为同一值。密钥仅保存在服务端与 coturn，不会下发给客户端。
4. 若节点位于 NAT 后，取消注释并填写 `turnserver.conf` 中的 `external-ip=公网IP/内网IP`，配置对应端口映射。
5. 放行防火墙端口：TCP/UDP `3478` 与 UDP `49160–49200`（TCP 3478 用于客户端 TCP 连 TURN，UDP 范围用于媒体/数据中继）。
6. 在本目录执行：

```bash
docker compose up -d --build
```

## 网络与配置说明

- **大厅监听**：默认监听 `127.0.0.1:8080`，建议由同机反向代理提供 `wss://大厅域名/ws`。如需客户端直连，将 `listen` 改为 `0.0.0.0:8080` 并放行 TCP `8080`。
- **TURN 协议**：`turn.urls` 支持多个 `turn:` / `turns:` 地址。若使用 `turns:`，需自行在 `turnserver.conf` 配置证书、启用 TLS 并放行对应端口。
- **凭据有效期**：入房授权时按会话签发临时凭据（`过期时间戳:会话ID` + Base64 HMAC-SHA1），`ttlSec` 默认 `600` 秒（可配 `1–86400` 秒）。当前不支持会话内自动续签，长时中继建议适当调大，且需保证大厅与 coturn 系统时间同步。
- **仅用 STUN（关闭 TURN）**：将 `turn.urls` 设为 `[]`、`turn.staticAuthSecret` 设为 `""` 即可。STUN 仅辅助直连，TURN 会在无法直连时转发游戏数据并消耗中继带宽。
