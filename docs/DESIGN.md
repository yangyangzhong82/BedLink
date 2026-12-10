# BedLink 设计文档

本文档说明 BedLink 当前实现的系统架构、客户端机制、中心服协议与已知限制。

## 1. 概述与设计边界

BedLink 由三部分组成：

1. **客户端模组（C++20 / LeviLamina Client）**：接管 BedLink 房间对应的 `NetherNet` 信令，提供游戏内 OreUI 大厅页面、快捷设置窗口与 `/bedlink` 命令。
2. **中心信令与大厅服务（Go / WebSocket）**：维护在线房间列表与入房授权，转发 WebRTC（SDP / ICE）信令，并可签发短期 TURN 凭据。
3. **STUN / TURN 中继（可选 `coturn`）**：优先 P2P 直连，对称 NAT 环境下回落到 TURN 中继。

**核心边界**：

- **复用原生传输栈**：直接利用 Bedrock 内置 `NetherNet`（WebRTC DataChannel），不自建虚拟网卡，也不经中心服转发游戏数据。
- **不干扰原版联机**：信令路由按 `(localId, remoteId)` 白名单精确分流，未命中 BedLink 路由的流量全部透传给原版通道（Xbox 好友、Realms 等不受影响）。
- **版本基线**：Windows x64、Bedrock `1.26.60.05`、LeviLamina Client `26.60.14`+、Go `1.24+`。

---

## 2. 系统架构与核心流程

```text
房主客户端 (BedLink)                            客机客户端 (BedLink)
  ├─ ServerNetherNetConnector                     ├─ ClientNetherNetConnector
  ├─ SignalingRouter (双路路由)                   ├─ SignalingRouter (双路路由)
  └─ LobbyClient / OreUI 页面                     └─ LobbyClient / OreUI 页面
        │                                               │
        └────────── WSS (房间管理 / 授权 / 信令) ────────┘
                                │
                    BedLink 中心信令服 (Go)
                                │ 签发短期 HMAC TURN 凭据
                          STUN / coturn
        │<====== WebRTC DataChannel (P2P / TURN) =======>│
```

### 核心交互流程

1. **握手与同步**：客户端连接 `GET /ws` 后发送 `hello`（携带本地 ID、临时昵称 `BedLink-XXXX`、游戏版本与协议号）；服务端回 `welcome`（`sessionId`、心跳间隔、公共 STUN），客户端随后发 `room.list` 获取快照，并持续接收 `room.delta` 增量更新。
2. **房主发布房间**：房主开启多人世界后，`ServerNetherNetConnector::$host` 记录托管 ID。通过设置页或 `/bedlink create` 发送 `room.create`，服务端校验后建房并广播 `room.delta(upsert)`。
3. **客机入房与 ID 绑定**：
   - 客机在主菜单尚未创建游戏 Transport 时，先用随机临时 ID（`browseId`）浏览并发送 `room.join_request`。
   - 服务端校验协议版本与人数后，签发 10 分钟信令授权及 STUN/TURN 列表，向房主下发 `room.peer_authorized`，向客机下发 `room.join_approved`（此时才暴露 `hostNetherNetId`）。
   - 客机设置路由和中继配置，在主线程调用 `joinRemoteServerWithAddress`。
   - 当游戏真正进入 `ClientNetherNetConnector::$connect` 时，若客机实际分配的 Transport ID 与临时 ID 不同，客户端通过 `room.bind_guest` 在同一 WebSocket 上迁移授权与中继配置，同时保留原房间名额；服务端向房主补发旧 ID 的 `room.peer_left` 和新 ID 的 `room.peer_authorized`。
4. **信令交换与建连**：双方 `NetherNet` 发出的 SDP/ICE 信令经 `SignalingRouter` 封装为 `signal.send`，服务端鉴权后以 `signal.deliver` 投递给对端，由对端回注至 `ISignalingEventHandler::OnSignalingEvent`，交回原版 WebRTC 完成建连。
5. **退出与清理**：客机主动退出、取消入房或退出世界时发送 `room.leave`，服务端撤销授权并通知房主 `room.peer_left`；房主关闭房间、停止世界托管或 WebSocket 断线时，服务端销毁房间并广播 `room.delta(remove)`。

---

## 3. 客户端模组设计

### 3.1 目录结构

```text
src/
├── mod/          # Entry 生命周期（配置初始化、模块启停、禁止热卸载）
├── Config/       # Reflectable JSONC 配置读写与缺失项补齐
├── I18n/         # zh_CN / en_US 文案加载
├── network/
│   ├── NetherNetHooks.h/.cpp   # 5 个 NetherNet 底层 Hook
│   ├── SignalingRouter.h/.cpp  # 双路信令路由、Transport 绑定与中继配置
│   └── AsyncUtil.h/.cpp        # 完成态 Async<T> 与 AsyncBase 链接补丁
├── signaling/
│   ├── WsClient.h/.cpp         # WinRT MessageWebSocket 异步收发队列
│   └── LobbyClient.h/.cpp      # 会话状态机、心跳重连、命令、入房与 UI 桥接
└── ui/
    ├── LobbyPage.h/.cpp/.js    # OreUI 资源 Hook 与嵌入式 React 大厅/建房页面
    ├── OreUIInjection.h/.cpp   # 独立、可回归检查的语义锚点变换
    └── LobbySettings.h/.cpp/.rc# 独立线程 Win32 快捷设置弹窗
```

### 3.2 Hook 与事件

以下符号自 `levilamina 26.60.14`（client 包）起为 `MCAPI`（更早版本为 `MCNAPI`，不可用）：

| 目标 | 职责 |
| :--- | :--- |
| `NetherNetTransportFactory::$createTransport` | 登记 `Transport` 与本地 P2P ID，包装 deleter 在释放时摘除绑定，并应用已缓存的中继配置和离线兜底通道 |
| `NetherNet::SimpleNetworkInterfaceImpl::$SetSignalingInterface` | 通过 `thisFor<Transport>()` 获取基类指针，将原版信令接口包装为 `RoutedSignaling` |
| `ServerNetherNetConnector::$host` / `$disconnect` | 记录或清除本地世界当前托管 ID（`gHostingId`） |
| `ClientNetherNetConnector::$connect` | 客机建连前核对真实 Transport ID，必要时触发 `room.bind_guest` 并迁移中继配置 |
| `ClientInstance::$update` | 主客户端每 50ms 驱动一次 `Lobby::tick()`，并在主线程发起入房调用 |
| `OreUI::HybridResourceHandler::$onResourceRequest` | 扫描菜单 JS 的 OreUI 语义组件结构并分别注入世界页、设置页入口，同时响应 `/hbui/bedlink-<random>/*.json` 虚拟请求 |

订阅的 LeviLamina 事件：

- `ClientCancelJoinLevelEvent` / `ClientExitLevelEvent`：标记客机取消或离场，触发清理路由与 `room.leave`。
- `ClientCommandRegisterEvent`：注册 `/bedlink` 客户端命令。
- `KeyInputEvent`：捕获 `toggleHotkeyVk`（默认 `F8`）打开 Win32 设置窗口。

**链接补丁**：客户端内联未导出的 5 个符号由模组提供最小定义——`Bedrock::PubSub::Subscription::Subscription()`、`NetherNet::NetworkID::NetworkID()`、`NetherNet::SignalingEvents::MessageReceived::MessageReceived()`、`PlayerJoinWorldContext::PlayerJoinWorldContext()` 和 `Bedrock::Threading::AsyncBase::getAsyncDiagnosticInfo() const`。

### 3.3 双路信令路由（`SignalingRouter`）

- **路由表**：受 `std::shared_mutex` 保护，分为房主侧 `mAuthorizedGuests`（`(localId, guestId) -> expireAt`）和客机侧 `mJoinTarget`（`(localId, hostId)`）。
- **发送分流**：`RoutedSignaling::SendSignal` 检查 `from`、`to` 是否为 P2P ID 且命中当前路由表。命中则调用出站回调入队 `signal.send` 并返回完成态 `Async<ESessionError>`；未命中则转发给原生 `ISignalingInterface`。
- **无原生通道兜底**：当 Transport 未收到过原版 `SetSignalingInterface` 调用（如离线/未登录 Xbox）且存在活跃 BedLink 路由时，`updateFallback` 主动注入 `native = nullptr` 的 `RoutedSignaling`；路由清空时撤回。
- **接收回注**：`deliver` 校验路由后，在持有 `TransportBinding::mutex`（递归锁，防止对象释放竞态与同线程重入）时构造 `MessageReceived` 回调 `OnSignalingEvent`。
- **中继注入**：`applyRelayConfig` 按 `localId` 缓存并调用 `transport->SetRelayConfig(servers)`；客机绑定真实 Transport ID 时自动迁移配置。服务端未下发 `iceServers` 时，依次回落到 `welcome.stunServers` 与 `config.fallbackStunServers`。
- **锁顺序**：调用游戏函数（`SetSignalingInterface`、`OnSignalingEvent`、原生 `SendSignal`）前先释放 `mBindingMutex` 和 `mRouteMutex`，避免 Hook 重入死锁。

### 3.4 会话与入房（`LobbyClient` / `WsClient`）

- **`WsClient`**：基于 WinRT `MessageWebSocket`，仅收发 UTF-8 文本帧，单帧上限 `1 MiB`，收发队列各上限 128 条；建连超时 10 秒，单次写入超时 5 秒。
- **保活与重连**：心跳间隔取服务端下发值（钳制在 `100ms–60s`，默认 5 秒），超时阈值 `3 × heartbeat`。连接失败或中断后清空房间和路由，按 `reconnectBaseMs`（钳制在 `100ms–30s`）指数退避重连，上限 30 秒。
- **身份切换**：若非客机建连期间本地托管 ID 或唯一 Transport ID 变化，或房主停止托管，自动重连以让服务端清理旧会话状态。
- **客机入房**：主线程检查当前不在世界内后，使用 `Social::ConnectionType::WebSocketsWebRTCJsonRpcSignaling` 和 `NetworkType::External` 调用 `client.getMinecraftGame_DEPRECATED().joinRemoteServerWithAddress(...)`。

### 3.5 UI 设计

- **OreUI 注入（`LobbyPage`）**：
  - 扫描菜单脚本中的 OreUI 路由和组件结构，在匹配到世界页或设置页时注入嵌入式 React 组件 `LobbyPage.js`（作为 Win32 `RCDATA` 打包进 DLL），复用原版按钮、输入框与焦点系统。
  - 注入变换独立于游戏 API，`scripts/check-oreui-injection.ps1` 用旧版与变量改名 fixture 检查双页、单页、拒绝歧义锚点，并对变换结果执行 JavaScript 语法检查。
  - **游戏 → 世界**页注入“联机大厅”按钮（`Panel`：房间列表、加入/退出、内嵌大厅设置）；**设置**页多人游戏项旁注入“创建联机房间”（`SettingsCreatePanel`：发布房间、查看房号与人数、关闭房间）。
  - 前后端通过带 128 位随机路径前缀的虚拟资源通信：前端根据连接状态自适应轮询 `/hbui/bedlink-<random>/state-<ticket>.*.json` 获取状态快照；写操作编码为 URL-safe Base64 JSON 请求 `/hbui/bedlink-<random>/act-b64-<payload>.*.json`，C++ 侧同时兼容旧十六进制请求并投递至 `ClientThreadExecutor` 执行。
  - 若游戏更新导致脚本锚点不匹配，自动放弃注入并记录警告，不影响基础功能。
- **Win32 快捷设置（`LobbySettings`）**：独立 STA 线程运行原生对话框（`LobbySettings.rc`），点击保存后投递到客户端线程调用 `applyLobbySettings` 持久化配置并立即触发重连。

### 3.6 线程模型

| 线程 | 负责内容 | 同步方式 |
| :--- | :--- | :--- |
| 客户端主线程 | `Lobby::tick()`、命令执行、客机入房、信令回注、`applyLobbySettings` | `LobbyClient` 内部 `mutex` 串行保护 |
| NetherNet 回调线程 | `RoutedSignaling::SendSignal`、Hook 回调 | `mRouteMutex` 共享读锁；出站仅写入 `WsClient` 发送队列，不做阻塞 I/O |
| WinRT WebSocket 回调 | 接收文本帧、断线通知 | `WsClient` 内部队列锁，仅入队不解析业务 |
| OreUI 资源 / Win32 对话框线程 | 响应页面状态读取、对话框消息循环 | 读快照加锁；写动作统一通过 `ClientThreadExecutor` 切回主线程 |

---

## 4. 中心信令服设计（Go）

### 4.1 模块与运行模型

```text
server/
├── cmd/bedlink-server/
│   ├── main.go         # 启动参数 (-config/-listen/-stun)、HTTP /ws 挂载
│   └── config.go       # 严格 JSON 配置加载（自动生成默认配置、兼容 UTF-8 BOM）
├── internal/
│   ├── lobby/
│   │   ├── hub.go      # WebSocket 升级、连接生命周期、消息分发
│   │   ├── room.go     # 房间增删查、入房审批与客机 ID 迁移
│   │   ├── signal.go   # 房间级信令鉴权与转发
│   │   └── session_test.go # 端到端集成测试 (TestLobbySession)
│   └── turn/
│       └── credentials.go  # coturn HMAC-SHA1 临时凭据签发
└── deploy/             # Dockerfile、docker-compose.yml、coturn 模板与部署说明
```

- 全内存状态，零外部数据库依赖，`Hub.mu` 统一保护 `peers`（`map[uint64]*client`）与 `rooms`（`map[string]*room`）。
- 每个连接拥有独立 `writeLoop` 协程和容量 64 的出站通道；队列满时主动断开慢客户端，防止阻塞大厅。
- WebSocket 读上限 `512 KiB`，读超时 `15s`（`3 × 5s` 心跳），单次写超时 `5s`。

### 4.2 WebSocket 协议

路径为 `GET /ws`，消息均为 UTF-8 JSON 文本帧，统一信封格式：

```json
{
  "type": "room.create",
  "reqId": "create",
  "ts": 1765190400000,
  "payload": {}
}
```

请求失败时返回 `type: "error"`（`payload: { "code", "message" }`）。

| 方向 | `type` | 关键 `payload` 字段 | 说明 |
| :--- | :--- | :--- | :--- |
| C → S | `hello` | `clientNetherNetId`, `playerName`, `mcVersion`, `protocolVersion`, `modVersion?` | 握手首包；未握手前拒绝其他消息 |
| S → C | `welcome` | `sessionId`, `heartbeatIntervalMs`, `stunServers[]` | 握手成功并下发心跳间隔与 STUN |
| C → S | `ping` | `clientTs` | 心跳保活 |
| S → C | `pong` | `clientTs`, `serverTs` | 心跳响应 |
| C → S | `room.list` | `chunked?`, `filter?: { protocolVersion?, keyword?, region? }` | 设置 `chunked: true` 后可接收多页快照，每页最多 64 个房间，房间数据最多 256 KiB |
| S → C | `room.snapshot` | `rooms[]`, `append?` | 首页替换列表，`append: true` 的后续页追加。旧客户端接收单页快照，超出首帧预算的房间通过 `room.delta` 补齐 |
| S → C | `room.delta` | `op: "upsert" / "remove"`, `roomId`, `room?` | 房间变更广播 |
| C → S | `room.create` | `roomName`, `worldName`, `maxPlayers`, `hostNetherNetId`, `gameMode?`, `region?`, `tags?`, `password?` | 建房（仅允许空密码，单会话限 1 个房间） |
| S → C | `room.created` | `roomId`, `room` | 建房确认 |
| C → S | `room.join_request` | `roomId`, `guestNetherNetId`, `protocolVersion` | 客机申请入房 |
| S → Host | `room.peer_authorized` | `roomId`, `guestNetherNetId`, `guestName`, `iceServers[]`, `ttlSec` | 通知房主放行客机并下发 ICE 配置 |
| S → Guest | `room.join_approved` | `roomId`, `hostNetherNetId`, `roomName`, `worldName`, `iceServers[]`, `ttlSec` | 批准入房并下发房主 ID 与 ICE 配置 |
| C → S | `room.bind_guest` | `roomId`, `guestNetherNetId` | 客机迁移真实 Transport ID，保留名额与剩余 TTL |
| S → Guest | `room.guest_bound` | `roomId`, `guestNetherNetId` | 确认 ID 迁移完成 |
| C → S | `room.close` / `room.leave` | `roomId` | 房主关房或客机退房 |
| S → C | `room.closed` / `room.left` | `roomId` | 确认关房或退房 |
| S → Host | `room.peer_left` | `roomId`, `guestNetherNetId` | 客机退房、断线或换 ID 时通知房主撤销旧路由 |
| C → S | `signal.send` | `roomId`, `from`, `to`, `messageId`, `data` | 发送原始信令（`data` 长度 1–65536 字节） |
| S → C | `signal.deliver` | `roomId`, `from`, `to`, `messageId`, `data` | 鉴权后投递给对端 |
| S → C | `signal.sent` | `roomId`, `messageId` | 带 `reqId` 的信令已进入对端发送队列 |

**错误码**：`INVALID_REQUEST`、`HANDSHAKE_REQUIRED`、`ID_IN_USE`、`UNKNOWN_TYPE`、`ALREADY_IN_ROOM`、`HOST_ALREADY_ACTIVE`、`PASSWORD_UNSUPPORTED`、`ROOM_NOT_FOUND`、`PROTOCOL_MISMATCH`、`ROOM_FULL`、`SIGNAL_UNAUTHORIZED`、`PEER_OFFLINE`。

### 4.3 TURN 凭据与安全控制

- **TURN 临时凭据**：采用 coturn `use-auth-secret` 规范。入房审批或客机绑定时分别为房主和客机生成 `username = "<expiry>:<sessionId>"` 与 `credential = base64(HMAC-SHA1(staticAuthSecret, username))`，默认 `ttlSec = 600`（可配 `1–86400`）。未配置 `turn.urls` 和 `turn.staticAuthSecret` 时仅下发 STUN。
- **信令隔离**：仅允许同一房间内的房主与已获准且授权未过期的客机之间互发信令，禁止客机间互发；单条信令载荷上限 `64 KiB`。
- **防泄露与自动回收**：房间列表与增量广播不暴露 `hostNetherNetId`；连接断开后立即注销 `peers`、释放客机名额或关闭房主房间。

---

## 5. 已知限制与后续方向

**当前限制**：

- 模组包装的 Transport deleter 和 `RoutedSignaling` 由游戏对象持有，不支持运行时热卸载（`Entry::unload()` 返回 `false`）。
- 仅支持公开无密码房间，不支持房主踢人。
- 房间人数按大厅已获准且在线的客机连接计算，尚未同步游戏内实际玩家人数。
- OreUI 注入依赖世界页与设置页的语义组件结构，结构发生较大变化时对应页面会单独记录不支持日志；F8 与 `/bedlink` 命令提供独立回退入口。
- TURN 凭据暂无后台自动续签。签发配额用尽时只下发公共 STUN。

**后续方向**：

- 支持密码房间（服务端哈希校验）与房主管理面板（查看/踢出客机）。
- 接入 `NetherNetServerLocator` 同步世界元数据与游戏内实时人数。
- 跟踪新版本 OreUI 组件结构变化，补充新的语义锚点。
