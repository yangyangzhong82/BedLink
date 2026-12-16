# BedLink

BedLink 让 Minecraft 基岩版玩家通过同一个大厅分享本地世界，无需互加 Xbox 好友。**已有大厅地址的玩家只需安装客户端模组。** 自建大厅请看[启动大厅服务端](#启动大厅服务端)。

## 客户端安装与使用

房主和加入者都需要 Windows x64、Minecraft 基岩版 `1.26.60.05` 和 LeviLamina Client `26.60.14` 或更高版本。

### 第一次连接大厅

1. 把完整的 `BedLink` 文件夹放进游戏的 `mods` 目录，确认文件路径为 `mods/BedLink/BedLink.dll`，然后启动游戏。
2. 打开 **游戏 → 世界 → 联机大厅**。首次使用会显示配置页，也可以按 `F8` 打开设置。
3. 填入管理员提供的完整地址（如 `wss://lobby.example.org/ws`），保留末尾的 `/ws`。点击 **保存并连接**，看到 **已连接中心服** 即可。

### 和朋友联机

- **房主** 进入已开启“多人游戏”的本地世界，打开 **设置 → 创建联机房间**，填写房间名并发布。联机期间保持世界运行，结束时在同一页点击 **关闭房间**。
- **加入者** 在主菜单打开 **游戏 → 世界 → 联机大厅**，找到房间并点击 **加入**。点 **房间详情** 可查看版本和在线玩家。等待大厅批准时可点 **取消加入**，进入游戏加载页后使用原版取消按钮。

大厅短暂掉线时，BedLink 会尝试保留已建立的游戏连接并在后台重连大厅。房主仍在同一世界时会尝试重新发布。客机不会自动重新申请名额或重新加载世界。游戏连接本身也断开时，请返回大厅重新加入。

**房间公开且没有密码。** 同一大厅的其他玩家也能看到并加入。切换大厅会退出当前房间。

### 常见问题

| 现象 | 先检查什么 |
| --- | --- |
| 大厅连不上 | 按 `F8` 核对地址、端口和 `/ws`，再打开 **大厅诊断** 查看最近一次错误。 |
| 看不到朋友的房间 | 确认双方连接的是同一个大厅，房主已发布房间并保持世界运行。 |
| 能看到房间但进不去（如超时/断开码 83） | 先核对版本与空位，确认策略不是 `directOnly`，并检查防火墙与代理 TUN 网卡。详见 [直连失败排查](docs/USAGE.md#8-大厅诊断与常见问题排查) 或让管理员检查 [TURN 中继](server/deploy/README.md#embedded-turn)。 |
| 列表延迟与实际体验不同 | 列表用双方到大厅的延迟之和估算，游戏数据可能走另一条路径。 |

### 客户端命令

| 命令 | 说明 |
| :--- | :--- |
| `/bedlink` | 在自己托管的世界打开联机操作菜单 |
| `/bedlink connect` | 手动连接大厅（关闭自动连接时使用） |
| `/bedlink list` | 查看已同步的房间 ID 和房间名 |
| `/bedlink create <房间名>` | 将当前已开启多人联机的本地世界发布到大厅 |
| `/bedlink join <房间ID>` | 从主菜单加入指定房间 |
| `/bedlink leave` | 客机退出房间；房主执行时关闭房间 |
| `/bedlink settings` | 打开大厅快捷设置窗口 |

### 常用配置（`config.jsonc`）

首次启动会生成 `mods/BedLink/config/config.jsonc`。大厅地址和自动连接也可在 **大厅设置** 中修改。

| 配置项 | 默认值 | 说明 |
| :--- | :--- | :--- |
| `signalingUrl` | `""` | 中心信令服 WebSocket 地址（支持 `ws://` / `wss://`），留空时不连接大厅（界面设置会拒绝占位域名 `lobby.example.com`） |
| `displayName` | `""` | 大厅显示名（最多 256 个 UTF-8 字节），留空时自动使用游戏内玩家名 |
| `autoConnect` | `true` | 启动游戏后是否自动连接大厅 |
| `reconnectBaseMs` | `2000` | 断线重连基础间隔（毫秒，指数退避上限 30 秒） |
| `connectionStrategy` | `"auto"` | 游戏内大厅设置可切换自动 `auto`、优先直连 `preferDirect`、优先中继 `preferRelay`、仅中继诊断 `relayOnly`；配置文件另支持 `directOnly`（纯直连测试，会禁用中继）。下次建房或加入时生效 |
| `toggleHotkeyVk` | `119` | 快捷设置热键的 Windows VK 码（`119` = `F8`） |
| `defaultMaxPlayers` | `8` | 配置保留项；实际建房人数上限读取当前本地世界的多人游戏人数设置 |
| `defaultRegion` | `"CN"` | 建房默认区域标签 |
| `fallbackStunServers` | MiWiFi / Cloudflare STUN | 中心服未下发 STUN 时的本地兜底列表 |
| `language` / `logLevel` | `"zh_CN"` / `"Info"` | 界面语言与日志级别 |

## 启动大厅服务端

只有自建大厅的管理员需要运行 `bedlink-server`。世界存档仍由房主托管，游戏优先尝试 IPv4 或 IPv6 直连（P2P）。

1. 运行 `bedlink-server.exe`，首次启动会在程序旁生成 `bedlink-server.json`。停止服务后编辑该文件。
2. 按下表选择一种连接方式。示例中的域名和 IP 请换成自己的地址。
3. 重启服务，将完整的客户端地址发给房主和加入者。

| 使用场景 | 服务端设置 | 客户端地址示例 |
| --- | --- | --- |
| 同一局域网 | 将 `listen` 设为 `:32030`，允许局域网访问 TCP 32030 | `ws://192.168.1.10:32030/ws` |
| 公网（推荐 WSS） | 保留默认的 `127.0.0.1:8080`，配置[同机反向代理](server/deploy/README.md#nginx-反向代理) | `wss://lobby.example.org/ws` |

`:32030` 在支持双栈的系统上可同时监听 IPv4 和 IPv6。直接填写 IPv6 地址时要加方括号，如 `ws://[2001:db8::1]:32030/ws`。

**可选中继**　大厅 WebSocket 只传输少量信令，不走游戏流量；启用 [内置 TURN 或外部 coturn](server/deploy/README.md) 后，仅在 P2P 打洞失败时由 TURN 双向转发游戏数据（会消耗服务器出站带宽）。不想承担中继流量时可仅下发 STUN，由房主侧原版 Azure TURN 兜底。新版启动时会补全旧配置缺少的 `embeddedTurn` 字段，默认关闭，启用前请先核对公网地址、UDP 端口映射和带宽上限。

命令行参数包括 `-config <路径>`（指定配置文件）、`-listen` 和 `-stun`（仅本次覆盖）、`-healthcheck`（检查 `/healthz` 后退出）。

从源码运行（需 Go 1.24+）：

```powershell
cd server
go run ./cmd/bedlink-server -config bedlink-server.json
```

## 构建与自检

技术架构与协议说明见 [docs/DESIGN.md](docs/DESIGN.md)。使用编译好的客户端和服务端可跳过本节。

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

**从 VPS 测试跨网 ICE**：在 Windows 仓库目录运行 `.\scripts\build-check-room-windows.ps1`，默认生成 Windows x64 程序。ARM Windows VPS 使用 `-Architecture arm64`。将 `bin/check-room-windows-amd64.exe` 上传到 VPS，在 exe 同目录创建 `check-room.json`：

```json
{
  "url": "wss://你的大厅地址/ws",
  "roomId": "你的房间ID",
  "mode": "login",
  "connectionStrategy": "directOnly"
}
```

配置好后直接运行 `.\check-room-windows-amd64.exe`。`mode` 支持 `anonymous`、`login`、`join`、`activity`、`invite`。`connectionStrategy` 支持 `auto`、`directOnly`、`relayOnly`。用 `directOnly` 会禁用测试客机的 TURN 并双向过滤 relay 候选。成功时输出实际选中的本地和远端 ICE 候选及 `using_relay`。失败时输出双方交换的候选和建连耗时。Windows 使用 DPAPI 在当前用户下保存微软授权令牌。命令行参数仍可覆盖配置，例如添加 `-relay` 做 TURN 对照，前提是大厅给客机下发了 TURN 配置。`login` 只测试 NetherNet 数据通道和 `NetworkSettings`，不会模拟玩家登录或生成玩家。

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

- 房间人数包含已获准加入、正在连接的玩家。旧版房主未上报世界人数时，按大厅连接数统计。
- 游戏更新后若联机入口未显示，可按 `F8` 设置大厅地址，或使用上面的 `/bedlink` 命令。
- 不支持游戏运行期间热卸载，请退出游戏后再卸载模组。

## License

CC0-1.0 © LeviMC (LiteLDev)
