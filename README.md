# BedLink

Minecraft Bedrock 客户端多人联机大厅模组（LeviLamina Client）。无需添加 Xbox 好友、无需端口映射，即可将本地存档发布为公开房间，或一键加入他人房间。

技术架构与协议说明见 [docs/DESIGN.md](docs/DESIGN.md)。

## 环境要求

- **客户端**：Windows x64、Minecraft Bedrock `1.26.60.05`、LeviLamina Client `26.60.14` 及以上
- **大厅服务端**：Go `1.24+`（或直接使用编译产物 / Docker 部署）

## 客户端安装与使用

将整个 `BedLink/` 目录安装到游戏 `mods/BedLink/` 下并启动游戏。首次启动会自动将默认模板复制到 `mods/BedLink/config/config.jsonc`。

### 游戏内界面

- **浏览与加入房间**：在主菜单 **游戏 → 世界** 页点击与“创建新世界”同行的 **联机大厅**，查看公开房间、房主、人数、游戏版本、协议号、经大厅估算延迟与在线玩家，点开 **房间详情** 可查看世界名称、游戏模式、地区、房间 ID 及双方大厅延迟，点击 **申请加入** 即可连入。页面右上角 **大厅设置** 可修改中心服地址与自动连接（未配置地址时进入大厅页会直接显示配置界面）。
- **发布与关闭房间**：进入已开启“多人游戏”的本地世界，打开 **设置**，在 **多人游戏** 旁选择 **创建联机房间**，填写房间名发布；发布后可查看当前人数、在线玩家和房间 ID，或随时 **关闭房间**。
- **世界内命令表单**：进入自己托管的本地世界后，输入 `/bedlink` 可打开游戏内 DDUI 操作表单，用于连接大厅、刷新状态与房间列表、创建/关闭房间、查看公开房间 ID 以及修改大厅设置。
- **快捷设置弹窗**：随时按 `F8`（默认热键）或输入 `/bedlink settings`，填写完整中心服地址（如 `wss://lobby.example.org/ws` 或 `ws://192.168.1.10:8080/ws`）并点击 **保存并连接**。切换中心服会自动退出原房间。

### 客户端命令

| 命令 | 说明 |
| :--- | :--- |
| `/bedlink` | 在自己的本地世界打开 DDUI 操作表单，可连接大厅、查看房间、创建或关闭房间，以及修改大厅设置 |
| `/bedlink connect` | 手动连接大厅（关闭自动连接时使用） |
| `/bedlink list` | 查看已同步的房间 ID 和房间名 |
| `/bedlink create <房间名>` | 将当前已开启多人联机的本地世界发布到大厅 |
| `/bedlink join <房间ID>` | 在主菜单申请加入指定房间 |
| `/bedlink leave` | 客机退出房间；房主执行时关闭房间 |
| `/bedlink settings` | 打开大厅快捷设置窗口 |

### 常用配置（`config.jsonc`）

| 配置项 | 默认值 | 说明 |
| :--- | :--- | :--- |
| `signalingUrl` | `""` | 中心信令服 WebSocket 地址（支持 `ws://` / `wss://`），留空时不连接大厅（界面设置会拒绝占位域名 `lobby.example.com`） |
| `displayName` | `""` | 大厅显示名（最多 256 个 UTF-8 字节），留空时自动使用游戏内玩家名 |
| `autoConnect` | `true` | 启动游戏后是否自动连接大厅 |
| `reconnectBaseMs` | `2000` | 断线重连基础间隔（毫秒，指数退避上限 30 秒） |
| `toggleHotkeyVk` | `119` | 快捷设置热键的 Windows VK 码（`119` = `F8`） |
| `defaultMaxPlayers` | `8` | 配置保留项；实际建房人数上限读取当前本地世界的多人游戏人数设置 |
| `defaultRegion` | `"CN"` | 建房默认区域标签 |
| `fallbackStunServers` | MiWiFi / Cloudflare STUN | 中心服未下发 STUN 时的本地兜底列表 |
| `language` / `logLevel` | `"zh_CN"` / `"Info"` | 界面语言与日志级别 |

## 启动大厅服务端

直接运行 `bedlink-server`（Windows 为 `bedlink-server.exe`）。首次启动会在程序同目录生成默认配置文件 `bedlink-server.json`：

```json
{
    "listen": "127.0.0.1:8080",
    "stunServers": [
        "stun:stun.cloudflare.com:3478"
    ],
    "allowedOrigins": [],
    "logLevel": "info",
    "enableMetrics": false,
    "turn": {
        "urls": [],
        "staticAuthSecret": "",
        "ttlSec": 600
    }
}
```

- **同机反向代理（推荐）**：保持 `127.0.0.1:8080`，由反向代理将 `wss://你的域名/ws` 转发至 `ws://127.0.0.1:8080/ws`。
- **客户端直连**：将 `listen` 改为 `0.0.0.0:8080` 并放行 TCP 8080，客户端填写 `ws://服务器IP:8080/ws`。
- **命令行参数**：`-config <路径>` 指定配置文件；`-listen`、`-stun` 可临时覆盖本次启动配置；`-healthcheck` 探测当前监听地址的 `/healthz` 后退出。
- **服务端运维**：Nginx 反代、健康检查、监控，以及 Docker Compose 与 `coturn` 部署见 [server/deploy/README.md](server/deploy/README.md)。

从源码运行（需 Go 1.24+）：

```powershell
cd server
go run ./cmd/bedlink-server -config bedlink-server.json
```

## 构建与自检

**构建客户端模组**（产物输出至 `bin/BedLink/`）：

```powershell
xmake f -a x64 -m release -p windows --toolchain=clang-cl --target_type=client -y
xmake -y
```

**服务端联调自检**（在仓库根目录执行）：

```powershell
.\scripts\check-lobby.ps1
```

脚本会运行 Go 集成测试，在本地随机端口启动临时大厅，自动验证建房、查房、入房、双向信令转发与断线清理。

**OreUI 注入回归检查**（需要 `clang++` 和 Node.js）：

```powershell
.\scripts\check-oreui-injection.ps1
```

检查双页、独立页面、函数改名、未知布局和重复注入。使用真实的 LobbyPage.js 和模拟的 React、Facet、资源请求执行大厅与建房操作，同时检查中英文标签。修改 OreUI 后运行此命令。

可追加参数 `-BundlePath '实例目录\data\gui'`，脚本会按 `dist/hbui/index.html` 选择菜单包，也可以直接传入菜单 JS 文件。实包检查会核对按钮、输入框、间距组件和 Facet 函数特征，并检查双页注入和生成脚本语法。特征不匹配时需人工确认版本变化。不会执行原版菜单包，原生组件和焦点行为仍需在游戏中确认。

## 当前限制

- 仅支持公开无密码房间；房主端实时上报本地世界人数与在线玩家，服务端同时为刚获准入房、尚未连入世界的客机预留名额（未上报世界人数的旧版客户端回退按大厅连接数统计）。
- OreUI 页面入口按菜单脚本中的语义组件结构动态匹配，不再依赖 bundle 文件名哈希；若布局仍不匹配，仍可通过 `F8` 与 `/bedlink` 命令使用查房、建房、入房和诊断功能。
- 不支持游戏运行期间热卸载，请退出游戏后再卸载模组。

## License

CC0-1.0 © LeviMC (LiteLDev)
