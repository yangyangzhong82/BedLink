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
- **Windows / NAT VPS 内置中继**：无需额外安装 coturn，可指定不连续的 UDP 映射端口。默认关闭，见 [内置 TURN 部署](server/deploy/README.md#embedded-turn)。
- **服务端运维**：Nginx 反代、健康检查、监控，以及 Docker Compose 与 `coturn` 部署见 [server/deploy/README.md](server/deploy/README.md)。

从源码运行（需 Go 1.24+）：

```powershell
cd server
go run ./cmd/bedlink-server -config bedlink-server.json
```

## 构建与自检

**构建客户端模组和大厅中心服**（需 Go 1.24+，可通过 `PATH` 或 `build/bedlink-go/go/bin/go.exe` 提供）：

构建产物为 `bin/BedLink/` 下的客户端模组和 `bin/bedlink-server.exe`（Windows x64）。

```powershell
xmake f -a x64 -m release -p windows --toolchain=clang-cl --target_type=client -y
xmake -y
```

**单人测试已发布的房间**（无需第二台电脑，邀请模式需要另一个账号）

在游戏里发布房间并保持世界运行，在仓库根目录执行 `.\scripts\check-room.ps1`。测试工具首次构建需要 Go 1.25+，之后可直接双击 `bin/check-room.exe`。首次输入和游戏相同的大厅地址，工具会自动生成 `bin/check-room.json`，以后直接按序号选房。修改文件中的 `url` 可更换默认大厅，已有配置时 `-url` 只覆盖本次运行。

```json
{
  "url": "ws://127.0.0.1:8080/ws"
}
```

| 选房后输入 | 命令行参数 | 通过条件 |
| :--- | :--- | :--- |
| 直接回车 | 默认 | 匿名客机收到 `NetworkSettings`。如果房主返回错误 37，请用 `y` 测试 |
| `y` | `-login` | 用微软账号完成 NetherNet 身份校验，收到 `NetworkSettings` 后停止 |
| `j` | `-join` | 模拟玩家登录，收到 `PlayerSpawn` 并发送初始化确认后退出 |
| `a` | `-activity` | 通过房主对当前账号可见的 Xbox 游戏活动申请进房，无需发送邀请，通过条件与 `j` 相同 |
| `i` | `-invite` | 确认房主的 Xbox 邀请并加入多人会话，再通过 BedLink 模拟进房，通过条件与 `j` 相同 |

```powershell
.\bin\check-room.exe -url ws://127.0.0.1:8080/ws -room 你的房间ID -join
```

`j`、`a` 和 `i` 使用 Gophertunnel v1.63.0，支持基岩版 1.26.60、协议 2225。工具会发送 `Login`，参与资源包协商并请求区块，建连和进房合计最多等待 90 秒。日志中的 `→` 表示客机发包，`←` 表示房主回包。**同账号登录可能被拒绝或导致原玩家掉线**，建议在测试存档中运行。

**免邀请活动测试**：输入 `a` 或使用 `-activity`。默认按房主的大厅显示名查找。若房主使用昵称，可运行 `.\bin\check-room.exe -activity -gamertag 房主的完整Xbox玩家代号`。工具核对房主、世界、协议和 NetherNet ID 后，通过 Xbox 申请加入该世界并等待游戏确认。Xbox 活动不可见、加入受限或游戏未确认时会停止，不自动切换到 `j`。这项测试不会更改好友关系或发送邀请。

**邀请对照测试**：选房后输入 `i`，或运行 `.\bin\check-room.exe -room 你的房间ID -invite`。用与房主不同的测试账号登录，核对房主的 Xbox 玩家代号（大厅昵称不同时手动输入）。提示等待后，请房主从当前游戏向显示的测试账号发送一次真实邀请，收到后在工具中输入 `y` 确认。此模式不代发邀请，不要求粘贴邀请链接或授权信息。

工具只等待指定房主最近的 Minecraft 邀请（最多 2 分钟）。加入 Xbox 会话后最多等待 30 秒，确认房主、世界和协议，再核对大厅返回的房主 NetherNet ID。未收到邀请、会话加入失败或房间不匹配都会停止，不自动改用 `j`。测试结束时工具退出已加入的会话和房间。

`y`、`j`、`a` 和 `i` 共用一次微软授权。Windows 下首次登录后，工具用当前用户的 DPAPI 加密保存登录令牌，之后自动复用或刷新，不保存密码。需要换号时，删除 `%LOCALAPPDATA%\BedLink\check-room\login.dat` 后重新登录。匿名握手不读取登录凭据。

联机身份会经大厅发给房主。仅在可信大厅测试自己的房间，远程连接建议使用 `wss://`。请勿分享授权码或凭据文件。

测试客机 `BedLinkCheck` 会短暂占用一个名额，结束后自动退房。大厅配置了 TURN 时，追加 `-relay` 可强制客机走中继。同机测试无法覆盖异地网络环境。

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
