# 大厅与 TURN 中继部署

玩家优先尝试 P2P 直连。若双方能连接大厅，却经常无法跨网进入世界，可配置 TURN 中继。**内置 TURN 和外部 coturn 任选一种。**

## 流量走向、带宽评估与中继选型

- **信令与中继分离**：中心大厅 WebSocket 只负责房间列表与建连前几 KB 的信令交换，不承载游戏流量；但一旦玩家 P2P 打洞失败并选中自建 TURN（内置 TURN 或外部 coturn），**全部游戏数据都会经该 TURN 节点双向转发**。
- **带宽与流量估算**：基岩版单人常态流量约 **20–80 KB/s**（0.2–0.6 Mbps），进图加载区块、快速跑图或大量实体同步时峰值可达 **200–500 KB/s**（1.5–4 Mbps），按流量计费约 **100–300 MB/小时/人**。中继转发时，房主与客机双方向的发包都会计入服务器出站带宽；一台 **5 Mbps** 出口带宽的服务器稳态大约可承载 5–10 个走中继的玩家，多人同时跑图时可能触顶引发高延迟。
- **控制带宽压力的建议**：
  1. 引导玩家默认使用 `auto` 或 `preferDirect`（能直连的不消耗中继带宽，优先鼓励玩家关闭代理 TUN、放行防火墙或开启双端 IPv6）。
  2. 按服务器出口带宽设置限速与配额：内置 TURN 调整 `maxBandwidthMbps` / `maxSessionBandwidthMbps`，外部 coturn 调整 `max-bps` / `total-quota`。
  3. **零自建中继方案**：如果不想承担游戏转发带宽，可保持关闭自建 TURN、只下发 `stunServers`。BedLink 会保留房主侧原版 PlayFab/Azure TURN，纯 P2P 打洞失败时仍可由原版 TURN 兜底（不消耗自建服务器带宽，但国内走微软海外节点时延迟可能偏高）。

## Windows / NAT VPS 内置 TURN <a id="embedded-turn"></a>

首次运行 `bedlink-server.exe` 会生成 `bedlink-server.json`。新版正常启动时会补齐旧配置缺少的 `embeddedTurn` 字段，保留已有值。只读配置无法写回时，服务端会记录警告并继续运行。

### 1. 确认端口

下表沿用自动生成的 TURN 端口，假设大厅设为 `"listen": ":32030"`。请按实际分配的端口调整防火墙和 VPS 映射。

| 端口 | 用途 | 对应配置 |
| --- | --- | --- |
| TCP 32030 | 大厅连接 | `listen` |
| UDP 32030 | TURN 入口 | `embeddedTurn.listenPort` |
| UDP 32031、32032 | 仅默认多端口模式需要映射 | `embeddedTurn.relayPorts` |

大厅支持双栈监听，内置 TURN 仅支持 IPv4。所有 TURN 端口须共用一个公网 IPv4，公网与内网端口号一一对应且相同。中继端口可以不连续。大厅已占用同号 TCP 端口时，保持 `tcp` 为 `false`。

### 2. 启用中继

停止服务，打开 `bedlink-server.json`。确认 `turn.urls` 为 `[]`、`turn.staticAuthSecret` 为 `""`。按下表示例修改已有的 `embeddedTurn`，保存后重启。

**NAT VPS 只有一个 UDP 映射时**，可将 `embeddedTurn` 设为以下内容。将域名和端口换成实际值。若大厅也使用 32030，只需映射 TCP 32030 和 UDP 32030。

```json
{
    "enabled": true,
    "publicHost": "turn.example.org",
    "listenPort": 32030,
    "singlePort": true,
    "tcp": false,
    "maxAllocations": 256,
    "maxSessionAllocations": 16,
    "maxBandwidthMbps": 25,
    "maxSessionBandwidthMbps": 5
}
```

单端口模式保留 P2P 直连。需要中继时，房主和加入者必须都能连接同一个内置 TURN 实例。两端通过入口收发数据，服务端在内存中转发。日志中的虚拟端口和 ICE 候选中的 `198.19.192.0/18` 地址无需映射。若需要单侧中继、与其他 TURN 互通，或客户端无法使用虚拟候选，请改回 `singlePort: false` 并配置和映射 `relayPorts`。

| 字段 | 示例值 | 说明 |
| --- | --- | --- |
| `enabled` | `true` | 开启内置中继，默认关闭 |
| `publicHost` | `"turn.example.org"` | 换成公网 IPv4 或仅解析到一个公网 IPv4 的域名，省略协议和端口。IP 变化后需重启 |
| `listenPort` | `32030` | TURN 入口端口 |
| `singlePort` | `false` | 默认使用多端口模式。设为 `true` 时只需一个 UDP 入口，忽略 `relayPorts` |
| `relayPorts` | `[32031, 32032]` | 多端口模式下每次分配占一个 UDP 端口，房主和加入者可能各占一个。单端口模式可省略 |
| `tcp` | `false` | 开启后额外监听同号 TCP 端口，UDP 入口仍会监听 |
| `maxAllocations` | `256` | 仅单端口模式生效。整个实例同时保留的中继分配数，跳过末段为 0 和 255 的虚拟地址后最多 16256 个 |
| `maxSessionAllocations` | `16` | 仅单端口模式生效。每个大厅会话同时保留的中继分配数，不能超过全局上限 |
| `maxBandwidthMbps` | `25` | 所有中继会话合计带宽上限，单位 Mbps |
| `maxSessionBandwidthMbps` | `5` | 每个会话的带宽上限，不能超过总上限 |

分配配额按活跃的 TURN 分配计数。直连协商和重连也可能临时占用名额，房主连接多名玩家时会共用房主的会话配额。达到上限后只拒绝新分配，已有分配关闭或到期后归还名额。两项配额省略或设为 `0` 时使用默认值，单会话默认值最多取全局上限。

首次启用会在配置旁生成 `<配置文件名>.turn.key`。**请限制文件访问权限，勿公开或分发密钥。** 临时凭据有效期由 `turn.ttlSec` 控制，默认 600 秒。

### 3. 确认是否可用

重启后请房主重新发布房间。在另一网络运行 `.\check-room.exe -relay -join`，选择同一大厅和房间。数据通道建立并收到 `NetworkSettings`，说明中继传输已打通。

| 日志 | 含义与处理 |
| --- | --- |
| `embedded TURN listening` | TURN 入口已监听。若外网连不上，核对公网地址和 UDP 映射。 |
| `TURN relay allocated` | 已分配中继端口。直连协商期间也可能出现，单凭这条日志无法判断最终路径。 |
| `TURN 中继分配已达上限` | `scope=global` 表示全局配额已满，`scope=session` 表示单会话配额已满。`active` 和 `limit` 分别为当前数量和上限。 |
| `TURN 无可用中继端口` | 多端口模式下检查端口占用及映射。单端口模式下检查虚拟端口分配情况，增加 UDP 映射无效。 |
| `TURN relay released` | 端口已释放。`bytes` 统计收发总量，`rate_drops` 大于 0 表示触发限速丢包。 |

<details>
<summary>可选方式 · 用 PowerShell 生成独立配置</summary>

若原配置未启用 TURN，把 `start-embedded-turn.ps1` 放在服务端程序旁，停止大厅后在该目录执行下方命令。请替换示例域名和端口，先自行配置防火墙和 NAT 映射。

```powershell
# 单端口模式
.\start-embedded-turn.ps1 -PublicHost turn.example.org -ListenPort 32030 -SinglePort

# 或使用多端口模式
.\start-embedded-turn.ps1 -PublicHost turn.example.org -ListenPort 32030 -RelayPorts 32031,32032
```

脚本根据原配置生成 `bedlink-server.nat.json` 并启动服务，已有文件不会被覆盖。原先用 `-listen` 临时指定的地址需写入配置。后续直接运行 `.\start-embedded-turn.ps1`。回退时先停止新进程，再用原配置启动。

</details>

## Linux / 外部 coturn

本目录提供面向 Linux 服务器的 Docker Compose 模板（使用 `host` 网络模式）。如需包含环境准备、防火墙放行、原生二进制 + `systemd`、Nginx 证书配置与升级排查的完整步骤，请参阅 [Linux 服务端部署指南](../../docs/SERVER_LINUX.md)。

### 快速部署

1. 将 `bedlink-server.example.json` 复制为同目录的 `bedlink-server.json`。
2. 将 `bedlink-server.json` 和 `turnserver.conf` 中的 `turn.example.org` 改为你的 TURN 节点域名，并解析到节点公网 IP。
3. 生成随机共享密钥（如 `openssl rand -hex 32`），替换大厅配置中的 `REPLACE_WITH_YOUR_RANDOM_SECRET`，并在 coturn 配置中取消 `static-auth-secret=` 的注释，填入同一密钥。
4. 若节点位于 NAT 后，取消注释并填写 `turnserver.conf` 中的 `external-ip=公网IP/内网IP`，配置对应端口映射。
5. 放行防火墙端口：TCP/UDP `3478` 与 UDP `49160–49200`（TCP 3478 用于客户端 TCP 连 TURN，UDP 范围用于媒体/数据中继）。
6. 在本目录执行：

```bash
docker compose up -d --build
```

### 网络与配置说明

- **大厅监听**：默认监听 `127.0.0.1:8080`，建议由同机反向代理提供 `wss://大厅域名/ws`。如需客户端直连，将 `listen` 改为 `0.0.0.0:8080` 并放行 TCP `8080`。
- **TURN 协议**：`turn.urls` 支持多个 `turn:` / `turns:` 地址。若使用 `turns:`，需自行在 `turnserver.conf` 配置证书、启用 TLS 并放行对应端口。
- **凭据有效期**：入房授权时按会话签发临时凭据（`过期时间戳:会话ID` + Base64 HMAC-SHA1），`ttlSec` 默认 `600` 秒（可配 `1–86400` 秒）。当前不支持会话内自动续签，长时中继建议适当调大，且需保证大厅与 coturn 系统时间同步。
- **关闭大厅提供的中继**　将 `embeddedTurn.enabled` 设为 `false`、`turn.urls` 设为 `[]`、`turn.staticAuthSecret` 设为 `""`，保留可用的 `stunServers`。原版客户端仍可能提供其他中继候选。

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
