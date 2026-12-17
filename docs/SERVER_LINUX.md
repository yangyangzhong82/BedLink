# BedLink 服务端 Linux 部署指南

本指南面向大厅管理员，提供在 Linux 服务器上安装、配置与运维 BedLink 中心大厅服务端（`bedlink-server`）的完整步骤。

BedLink 服务端只负责房间列表与建连前少量信令交换，世界存档仍由房主客户端托管。玩家优先尝试 P2P 直连，仅在打洞失败时回退到 TURN 中继。

---

## 目录

- [1. 部署前准备与方案选择](#1-部署前准备与方案选择)
- [2. 方案 A：Docker Compose 部署（大厅 + 外部 coturn）](#2-方案-adocker-compose-部署大厅--外部-coturn)
- [3. 方案 B：原生二进制 + systemd 部署（无 Docker / NAT VPS）](#3-方案-b原生二进制--systemd-部署无-docker--nat-vps)
- [4. 配置 Nginx 反向代理（公网推荐 WSS）](#4-配置-nginx-反向代理公网推荐-wss)
- [5. 分发给玩家的客户端地址](#5-分发给玩家的客户端地址)
- [6. 日常运维、监控与升级](#6-日常运维监控与升级)
- [7. 常见问题排查](#7-常见问题排查)

---

## 1. 部署前准备与方案选择

### 1.1 中继与部署方案对比

| 方案 | 适用场景 | 带宽与端口要求 |
| :--- | :--- | :--- |
| **不开自建 TURN（仅 STUN）** | 小带宽服务器，不想承担游戏转发流量 | 几乎不消耗流量；P2P 打洞失败时由房主侧微软原版 Azure TURN 兜底（国内延迟可能偏高） |
| **外部 coturn（Docker Compose）** | 有公网 IP 的独立 Linux 服务器（生产推荐） | 需放行 TCP/UDP `3478` 与 UDP `49160–49200`；走中继时按出口带宽计费 |
| **内置 TURN（单进程二进制）** | 仅开放少量 UDP 端口映射的 NAT VPS | 仅支持 IPv4，单端口模式最少只需 1 个 UDP 端口映射；支持内置限速 |

**带宽估算**：基岩版单人常态流量约 `20–80 KB/s`（`0.2–0.6 Mbps`），进图加载区块或跑图峰值可达 `200–500 KB/s`（`1.5–4 Mbps`）。走自建 TURN 时房主与客机双向流量均计入服务器出站带宽，一台 `5 Mbps` 出口的服务器稳态大约可承载 `5–10` 名走中继的玩家。

> **重要限制**：内置 TURN（`embeddedTurn.enabled: true`）与外部 coturn（`turn.urls` / `turn.staticAuthSecret`）**不能同时启用**，否则服务端会拒绝启动。

### 1.2 系统与软件要求

- 操作系统：Linux x86_64 或 ARM64（Ubuntu / Debian / CentOS / Rocky 等）
- **方案 A**：Docker 与 Docker Compose v2
- **方案 B**：Go `1.24+`（在服务器直接编译，或在本地交叉编译后上传）
- 公网环境建议准备一个域名，通过 Nginx 反向代理提供 `wss://` 加密连接

---

## 2. 方案 A：Docker Compose 部署（大厅 + 外部 coturn）

仓库在 [`server/deploy/`](../server/deploy/) 提供了面向 Linux 的 Docker Compose 模板，默认采用 `network_mode: host`。

### 第 1 步：安装 Docker（如已安装可跳过）

```bash
curl -fsSL https://get.docker.com | sh
sudo systemctl enable --now docker
docker compose version
```

### 第 2 步：拉取代码并进入部署目录

```bash
git clone https://github.com/yangyangzhong82/BedLink.git /opt/bedlink
cd /opt/bedlink/server/deploy
```

### 第 3 步：复制配置模板并生成随机密钥

```bash
cp bedlink-server.example.json bedlink-server.json
openssl rand -hex 32
```

记录 `openssl rand -hex 32` 输出的 64 位随机密钥，大厅与 coturn 必须填入同一密钥。

### 第 4 步：编辑 `bedlink-server.json`

> 服务端配置文件为严格 JSON 格式，不支持注释、尾逗号或未定义字段。

```json
{
    "listen": "127.0.0.1:8080",
    "stunServers": ["stun:turn.example.org:3478"],
    "allowedOrigins": [],
    "logLevel": "info",
    "enableMetrics": false,
    "turn": {
        "urls": [
            "turn:turn.example.org:3478?transport=udp",
            "turn:turn.example.org:3478?transport=tcp"
        ],
        "staticAuthSecret": "替换为第3步生成的随机密钥",
        "ttlSec": 600
    },
    "embeddedTurn": {
        "enabled": false,
        "publicHost": "",
        "listenPort": 32030,
        "singlePort": false,
        "relayPorts": [
            32031,
            32032
        ],
        "tcp": false,
        "maxAllocations": 256,
        "maxSessionAllocations": 16,
        "maxBandwidthMbps": 25,
        "maxSessionBandwidthMbps": 5
    }
}
```

字段调整说明：
- **`turn.example.org`**：替换为已解析到本机公网 IP 的域名。
- **`listen`**：
  - 使用同机 Nginx 反代（推荐）：保持 `"127.0.0.1:8080"`。
  - 不使用反代直接连接：改为 `"0.0.0.0:8080"`（或 `":8080"` 同时监听 IPv4/IPv6）。
- **`turn.ttlSec`**：TURN 临时凭据有效期（默认 `600` 秒，支持 `1–86400` 秒）。当前不支持会话内自动续签，长时联机建议适当调大（如 `3600` 或 `14400`），且需保证系统时间同步。
- **如果不想自建 TURN**：将 `stunServers` 改为 `["stun:stun.cloudflare.com:3478"]`，将 `turn.urls` 设为 `[]`、`turn.staticAuthSecret` 设为 `""`，并跳过第 5 步，启动时只运行 `docker compose up -d --build bedlink-server`。

### 第 5 步：编辑 `turnserver.conf`

编辑 `/opt/bedlink/server/deploy/turnserver.conf`：

```ini
use-auth-secret
static-auth-secret=替换为第3步生成的同一随机密钥
realm=turn.example.org
fingerprint

listening-port=3478
listening-ip=0.0.0.0
min-port=49160
max-port=49200
# 位于 NAT 后（如阿里云/腾讯云/AWS 等弹性公网 IP 网卡仅绑定内网 IP）时，
# 必须取消下行注释并替换为「公网IP/本机内网IP」：
# external-ip=203.0.113.10/192.168.1.10

no-tls
no-dtls
no-cli
no-multicast-peers
user-quota=12
total-quota=1200
# 单个会话和本实例的带宽上限（字节/秒，收发分别计算），按节点带宽调整
max-bps=1000000
bps-capacity=10000000
log-file=stdout
simple-log
```

可通过 `ip -4 addr show` 查看本机内网 IP。

### 第 6 步：放行系统防火墙与云安全组

须在**云厂商安全组**与**服务器本地防火墙**同时放行以下端口：

| 端口与协议 | 用途 | 备注 |
| :--- | :--- | :--- |
| TCP `443` | Nginx WSS 反向代理入口 | 配置 Nginx 反代时放行 |
| TCP `8080` | 大厅 WebSocket 直接访问 | 仅 `listen` 设为 `0.0.0.0:8080` 且不走反代时放行 |
| TCP/UDP `3478` | coturn STUN/TURN 入口 | 启用 coturn 时必需 |
| UDP `49160–49200` | coturn 中继数据端口 | 启用 coturn 时必需 |

Ubuntu / Debian（UFW）示例：

```bash
sudo ufw allow 443/tcp
sudo ufw allow 3478/tcp
sudo ufw allow 3478/udp
sudo ufw allow 49160:49200/udp
```

CentOS / Rocky（firewalld）示例：

```bash
sudo firewall-cmd --permanent --add-port=443/tcp
sudo firewall-cmd --permanent --add-port=3478/tcp
sudo firewall-cmd --permanent --add-port=3478/udp
sudo firewall-cmd --permanent --add-port=49160-49200/udp
sudo firewall-cmd --reload
```

### 第 7 步：构建并启动容器

```bash
cd /opt/bedlink/server/deploy
docker compose up -d --build
```

验证运行状态与健康检查：

```bash
docker compose ps
curl -i http://127.0.0.1:8080/healthz
```

返回 `HTTP/1.1 200 OK` 与 `ok` 表示大厅已就绪。

---

## 3. 方案 B：原生二进制 + systemd 部署（无 Docker / NAT VPS）

适合不使用 Docker 的环境，或需要启用**内置 TURN** 的 NAT VPS。

> 若计划在 Docker 中启用内置 TURN，注意 `docker-compose.yml` 默认以只读方式挂载单个配置文件，会导致无法生成 `.turn.key` 密钥文件；使用内置 TURN 推荐采用本节的原生二进制方式。

### 第 1 步：编译 Linux 二进制

**方式 1：在 Linux 服务器本机编译（需 Go 1.24+）**

```bash
git clone https://github.com/yangyangzhong82/BedLink.git /opt/bedlink
cd /opt/bedlink/server
CGO_ENABLED=0 GOOS=linux GOARCH=amd64 go build -o bedlink-server ./cmd/bedlink-server
```

ARM64 架构将 `GOARCH=amd64` 改为 `GOARCH=arm64`。

**方式 2：在 Windows 本地交叉编译后上传到 Linux（PowerShell）**

```powershell
cd server
$env:CGO_ENABLED = "0"
$env:GOOS = "linux"
$env:GOARCH = "amd64"
go build -o bedlink-server ./cmd/bedlink-server
```

使用 `scp` 将生成的 `bedlink-server` 上传至目标服务器。

### 第 2 步：创建专用运行用户与安装目录

```bash
sudo useradd --system --no-create-home --shell /usr/sbin/nologin bedlink
sudo mkdir -p /opt/bedlink-server
sudo install -o bedlink -g bedlink -m 755 bedlink-server /opt/bedlink-server/bedlink-server
sudo chown -R bedlink:bedlink /opt/bedlink-server
```

### 第 3 步：首次运行生成并修改配置

先试运行一次，程序会在同目录自动生成默认 `bedlink-server.json`，看到 `server listening` 日志后按 `Ctrl+C` 停止：

```bash
sudo -u bedlink /opt/bedlink-server/bedlink-server
```

根据场景编辑 `/opt/bedlink-server/bedlink-server.json`：

#### 场景 1：仅运行大厅（不自建 TURN）

- 搭配 Nginx 反代：保持 `"listen": "127.0.0.1:8080"`。
- 不套反代直连：将 `listen` 改为 `":8080"`（双栈）或 `"0.0.0.0:8080"`，并放行 TCP `8080`。
- 保持 `embeddedTurn.enabled` 为 `false`，`turn.urls` 为 `[]`，`turn.staticAuthSecret` 为 `""`。

#### 场景 2：NAT VPS 启用内置 TURN

以下示例假设 VPS 面板分配了内外同号的 TCP/UDP `32030` 映射（单端口模式）：

```json
{
    "listen": ":32030",
    "stunServers": ["stun:stun.cloudflare.com:3478"],
    "allowedOrigins": [],
    "logLevel": "info",
    "enableMetrics": false,
    "turn": {
        "urls": [],
        "staticAuthSecret": "",
        "ttlSec": 600
    },
    "embeddedTurn": {
        "enabled": true,
        "publicHost": "替换为公网IPv4或仅解析到唯一公网IPv4的域名",
        "listenPort": 32030,
        "singlePort": true,
        "tcp": false,
        "maxAllocations": 256,
        "maxSessionAllocations": 16,
        "maxBandwidthMbps": 25,
        "maxSessionBandwidthMbps": 5
    }
}
```

内置 TURN 配置要点：
- **关闭外部 TURN**：确保 `turn.urls` 为 `[]`、`turn.staticAuthSecret` 为 `""`。
- **`publicHost`**：只填域名或公网 IPv4（不带协议与端口），且必须解析为唯一的公网 IPv4；公网 IP 变动后需重启服务。
- **端口映射要求**：内置 TURN 仅支持 IPv4，公网端口与内网监听端口必须一一对应且端口号相同。大厅已占用同号 TCP 端口时保持 `"tcp": false`。
- **单端口 vs 多端口**：只有一个 UDP 映射时设 `"singlePort": true`；有多个 UDP 映射（可不连续）时可设为 `false` 并在 `relayPorts` 中填入额外 UDP 端口（如 `[32031, 32032]`）。
- **密钥安全**：首次启用会在配置旁自动生成 `/opt/bedlink-server/bedlink-server.json.turn.key`（默认 `0600` 权限），**请勿公开、提交到仓库或分发该文件**。

### 第 4 步：配置 systemd 托管与开机自启

创建 `/etc/systemd/system/bedlink-server.service`：

```ini
[Unit]
Description=BedLink Lobby Server
After=network-online.target
Wants=network-online.target

[Service]
Type=simple
User=bedlink
Group=bedlink
WorkingDirectory=/opt/bedlink-server
ExecStart=/opt/bedlink-server/bedlink-server -config /opt/bedlink-server/bedlink-server.json
Restart=always
RestartSec=3
TimeoutStopSec=15
LimitNOFILE=65535

[Install]
WantedBy=multi-user.target
```

启用并启动服务：

```bash
sudo systemctl daemon-reload
sudo systemctl enable --now bedlink-server
sudo systemctl status bedlink-server
```

---

## 4. 配置 Nginx 反向代理（公网推荐 WSS）

当 `bedlink-server.json` 的 `listen` 设为 `127.0.0.1:8080` 时，建议由同机 Nginx 提供 TLS 加密与建连限流，仅向公网代理 `/ws`。

### 第 1 步：安装 Nginx 并签发 TLS 证书

```bash
sudo apt update && sudo apt install -y nginx certbot python3-certbot-nginx
sudo certbot certonly --nginx -d lobby.example.org
```

执行前请先在域名服务商处将 `lobby.example.org` 解析到本机公网 IP，并临时放行 TCP `80` / `443`。

### 第 2 步：创建反代配置

创建 `/etc/nginx/conf.d/bedlink.conf`（参考 [`server/deploy/nginx.conf.example`](../server/deploy/nginx.conf.example)）：

```nginx
limit_req_zone $binary_remote_addr zone=bedlink_upgrade:1m rate=2r/s;

server {
    listen 443 ssl;
    listen [::]:443 ssl;
    server_name lobby.example.org;

    ssl_certificate /etc/letsencrypt/live/lobby.example.org/fullchain.pem;
    ssl_certificate_key /etc/letsencrypt/live/lobby.example.org/privkey.pem;

    location = /ws {
        limit_req zone=bedlink_upgrade burst=12 nodelay;
        limit_req_status 429;
        proxy_pass http://127.0.0.1:8080;
        proxy_http_version 1.1;
        proxy_set_header Host $http_host;
        proxy_set_header Upgrade $http_upgrade;
        proxy_set_header Connection "upgrade";
        proxy_read_timeout 60s;
    }

    location / {
        return 404;
    }
}
```

如果 `bedlink-server` 监听了其他端口，同步修改 `proxy_pass`。

### 第 3 步：检查配置并重载

```bash
sudo nginx -t && sudo systemctl reload nginx
```

---

## 5. 分发给玩家的客户端地址

部署完成后，将对应地址提供给玩家（客户端按 `F8` 或进入 **游戏 → 世界 → 联机大厅 → 大厅设置** 填写，**末尾必须包含 `/ws`**）：

| 部署方式 | 客户端填写地址示例 |
| :--- | :--- |
| Nginx HTTPS 反向代理（公网推荐） | `wss://lobby.example.org/ws` |
| 直接 IPv4 监听（如 `:8080` 或 NAT 映射 `:32030`） | `ws://203.0.113.10:8080/ws` |
| 直接 IPv6 监听 | `ws://[2001:db8::1]:8080/ws` |

---

## 6. 日常运维、监控与升级

### 6.1 查看日志

日志以 JSON 格式输出至标准错误（不含信令正文、房间密码与 TURN 凭据），可通过配置 `logLevel`（`debug` / `info` / `warn` / `error`）调整详略：

```bash
# Docker Compose 部署
cd /opt/bedlink/server/deploy
docker compose logs -f bedlink-server coturn

# systemd 部署
sudo journalctl -u bedlink-server -f
```

### 6.2 健康检查与 Prometheus 指标

- **健康探测**：
  - `GET /healthz` 正常时返回 `200 ok`，停机过程中返回 `503`。
  - 也可使用内置命令行参数探测：
    ```bash
    /opt/bedlink-server/bedlink-server -config /opt/bedlink-server/bedlink-server.json -healthcheck
    ```
- **Prometheus 监控**：
  - 将 `bedlink-server.json` 中的 `"enableMetrics"` 改为 `true` 并重启服务。
  - 从本机或内网采集 `http://127.0.0.1:8080/metrics`（不要通过 Nginx 对公网暴露 `/metrics`），提供 `bedlink_online_players` 与 `bedlink_active_rooms` 两项指标。

### 6.3 命令行参数参考

| 参数 | 说明 |
| :--- | :--- |
| `-config <路径>` | 指定配置文件路径（默认读取程序同目录的 `bedlink-server.json`） |
| `-listen <地址>` | 仅本次启动临时覆盖配置中的监听地址 |
| `-stun <列表>` | 仅本次启动临时覆盖 STUN 列表，多个地址以逗号分隔 |
| `-healthcheck` | 探测当前配置监听地址的 `/healthz` 后退出 |

### 6.4 停机与更新升级

服务端收到 `SIGINT` 或 `SIGTERM` 后会停止接收新连接，在 10 秒内向在线客户端发送关闭码 `1001` 并清理会话。

**Docker Compose 升级**：

```bash
cd /opt/bedlink
git pull
cd server/deploy
docker compose up -d --build
```

**systemd 原生二进制升级**：

```bash
cd /opt/bedlink
git pull
cd server
CGO_ENABLED=0 go build -o /tmp/bedlink-server ./cmd/bedlink-server
sudo systemctl stop bedlink-server
sudo install -o bedlink -g bedlink -m 755 /tmp/bedlink-server /opt/bedlink-server/bedlink-server
rm -f /tmp/bedlink-server
sudo systemctl start bedlink-server
```

---

## 7. 常见问题排查

| 现象或报错 | 排查与处理 |
| :--- | :--- |
| 启动失败，提示 JSON 格式错误或未知字段 | `bedlink-server.json` 为严格 JSON，移除注释、尾逗号，核对字段名大小写 |
| `内置 TURN 与外部 TURN 不能同时启用` | 二选一：启用内置 TURN 时清空 `turn.urls`（`[]`）与 `turn.staticAuthSecret`（`""`）；使用外部 coturn 时保持 `embeddedTurn.enabled: false` |
| `publicHost 必须指向唯一的公网 IPv4` | 内置 TURN 的 `publicHost` 不能填写内网 IP、协议前缀、端口号或解析出多个 A 记录的域名 |
| 客户端连接大厅失败或提示证书错误 | 核对地址末尾是否带 `/ws`；检查 Nginx 证书有效性与 `Upgrade`/`Connection` 头配置；检查 TCP `443` 或 `listen` 端口防火墙 |
| 玩家能看到房间但进房超时 / 断开码 `83` | 核对云安全组与系统防火墙是否放行 TURN 的 UDP 端口；使用外部 coturn 且服务器在 NAT 后时，检查 `turnserver.conf` 是否填写 `external-ip=公网IP/内网IP`，并核对系统时间同步（`timedatectl`） |
| 日志出现 `TURN 中继分配已达上限` | `scope=global` 表示实例全局配额已满，`scope=session` 表示单会话配额已满，按需调大 `maxAllocations` / `maxSessionAllocations` |
| 日志出现 `TURN relay released` 且 `rate_drops > 0` | 已触发带宽限速丢包，按服务器出口带宽评估后调整 `maxBandwidthMbps` / `maxSessionBandwidthMbps`（coturn 对应 `bps-capacity` / `max-bps`） |
