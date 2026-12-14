# 大厅与 coturn 部署

## Windows / NAT VPS 内置 TURN <a id="embedded-turn"></a>

`bedlink-server.exe` 已包含 TURN。未配置 `embeddedTurn` 时维持原行为，不会增加监听端口。内置和外部 TURN 二选一。

1. 在 VPS 面板确认有一个 UDP 监听端口和一组 UDP 中继端口。公网与内网端口号须相同，所有端口须共用同一公网 IPv4。端口可以不连续；Windows 防火墙也要允许这些端口。若大厅只用 TCP，可复用相同端口号的空闲 UDP 映射作为 TURN 监听端口，保持 `tcp: false`。不要使用 BDS、远程桌面等已占用的 UDP 端口。
2. 停止旧大厅，将新版 `bedlink-server.exe` 和本目录的 `start-embedded-turn.ps1` 放到原 `bedlink-server.json` 同目录。进入该目录，在 PowerShell 中运行下方命令。所有示例域名、端口都要换成自己的映射；脚本不会替你设置 NAT 或防火墙。

```powershell
.\start-embedded-turn.ps1 -PublicHost turn.example.org -ListenPort 32026 -RelayPorts 32027,32028
```

脚本复制原有 JSON 配置并加入下方顶层字段，生成 `bedlink-server.nat.json`；不覆盖已有文件。后续直接运行 `.\start-embedded-turn.ps1` 或 `.\bedlink-server.exe -config .\bedlink-server.nat.json`。若原服务用了 `-listen` 临时指定大厅地址，请将同一地址写入新配置的 `listen`。修改配置后重启。如果不用脚本，直接在原配置中添加以下字段并照常启动：

```json
"embeddedTurn": {
    "enabled": true,
    "publicHost": "turn.example.org",
    "listenPort": 32026,
    "relayPorts": [32027, 32028],
    "tcp": false,
    "maxBandwidthMbps": 25,
    "maxSessionBandwidthMbps": 5
}
```

- `publicHost` 填公网 IPv4 或仅解析到一个公网 IPv4 的域名，不加协议或端口。服务启动时解析，IP 变更后需重启。首次启动在配置文件旁生成 `<配置文件名>.turn.key`，限制目录访问权限，勿上传、分发或放进公开目录。保留 `turn.urls: []`、`turn.staticAuthSecret: ""`，凭据有效期沿用 `turn.ttlSec`（默认 600 秒，长局按需增大）。公网大厅建议使用 WSS。
- 一次分配占一个 UDP 中继端口，按需绑定、释放后复用。建议至少两个中继端口供房主和客机各申请一次；多网卡、同时进房、重连可能需要更多，端口数不等于玩家数。可选 `-tcp` 额外开启同号 TCP 入口，仍需 UDP 中继端口，且可能增加分配数。两端都在本机中继时通过本地回环转发。
- 默认按中继套接字收发的有效载荷合计限速，总计 25 Mbps、每会话 5 Mbps，超限丢包；不包括协议开销，双中继数据在两端分别计量。启动日志 `embedded TURN listening` 只代表入口已监听；`TURN relay allocated` 表示分配成功，释放时输出流量与限速丢包数。出现「无可用中继端口」时检查占用或增加映射。
- 重启后让房主重新发布房间，在异地运行 `.\check-room.exe -relay -join` 并选择相同大厅和房间。看到 `typ=relay` 只代表拿到候选；数据通道建立后收到 `NetworkSettings` 才说明传输已打通。若回退到旧配置，先停掉新进程再用原配置启动。

## Linux / 外部 coturn

本目录提供面向 Linux 服务器的 Docker Compose 模板（使用 `host` 网络模式）。

## 快速部署

1. 将 `bedlink-server.example.json` 复制为同目录的 `bedlink-server.json`。
2. 将 `bedlink-server.json` 和 `turnserver.conf` 中的 `turn.example.org` 改为你的 TURN 节点域名，并解析到节点公网 IP。
3. 生成随机共享密钥（如 `openssl rand -hex 32`），替换大厅配置中的 `REPLACE_WITH_YOUR_RANDOM_SECRET`，并在 coturn 配置中取消 `static-auth-secret=` 的注释，填入同一密钥。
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

大厅在凭据接近到期前复用同一会话的 TURN 凭据。整个大厅最多突发签发 64 份，之后每秒补充 2 份。配额用尽时，新申请先使用 STUN 直连。coturn 模板将单会话和实例总带宽分别设为 1 MB/s 和 10 MB/s，可以按节点容量调整。

## Nginx 反向代理

将 [nginx.conf.example](nginx.conf.example) 中的域名和 TLS 证书路径换成实际值，加载到同机 Nginx 的 `http` 配置。大厅监听地址与模板的 `proxy_pass` 一致时，客户端连接 `wss://大厅域名/ws`。模板保留客户端请求的 Host 和 Origin，只向公网代理 `/ws`。

原生客户端不发送 Origin 时可直接连接。同 Host 的浏览器请求也可直接连接。Web 控制台部署在其他域名或端口时，在 `allowedOrigins` 添加页面的完整来源，例如 `["https://console.example.org", "https://console.example.org:8443"]`。来源包含协议、主机和显式端口，填写时省略路径和尾斜杠。

## 健康检查、监控与日志

| 配置或端点 | 行为 |
| --- | --- |
| `GET /healthz` | 大厅正常接收连接时返回 `200 ok`。开始停机后，仍可到达的探测返回 `503`。Docker 健康探针使用配置中的 `listen` 地址访问该端点。 |
| `enableMetrics` | 默认 `false`。设为 `true` 后提供 `GET /metrics`，以 Prometheus 格式输出 `bedlink_online_players`（已完成 `hello` 的大厅会话数）和 `bedlink_active_rooms`（活跃房间数）。从大厅的内网监听地址采集。 |
| `logLevel` | 默认 `info`，可设为 `debug`、`info`、`warn` 或 `error`。JSON 日志写到标准错误，通过 `docker compose logs -f bedlink-server` 查看。 |

`info` 记录服务启停、会话建立、建房、入房、离房和断线。`warn` 记录 WebSocket 握手和大厅请求的拒绝原因。`debug` 同时记录完成 WebSocket 升级时的事件。日志中的 `remote_addr` 是直接连接大厅的地址，经反代时为代理地址。日志不包含信令正文、房间密码或 TURN 凭据。

收到 SIGINT 或 SIGTERM 后，大厅停止接受新连接，向现有 WebSocket 发送关闭码 `1001` 并清理会话。HTTP 和 WebSocket 共用 10 秒停机期限，Compose 留出 15 秒后再强制终止容器。
