# BedLink 多人联机大厅模组与中心信令服务器设计文档

> **状态**：Phase 1 进行中（工程改造、信令路由与 NetherNet Hook 已编译通过，待实机联调）  
> **客户端底座**：Minecraft Bedrock Edition Windows (x64) + LeviLamina **≥ 26.60.14** 客户端包（`LL_PLAT_C`）  
> **符号核验基准**：`xmake` 缓存的 `levilamina 26.60.14` **client** 包头文件（`D:\xmake-packages\l\levilamina\26.60.14\<hash>\include`，`manifest.txt` 中 `target_type = "client"`）；同版本 server 包头文件的 `MCAPI` 标记不可用于客户端判断  
> **参考源码**：`D:\kaifa\LeviLamina-1.2.0\LeviLamina\src`（仅作 API 用法参考）  
> **工程仓库**：`D:\kaifa\公布插件\BedLink`

---

## 1. 项目概述与目标

**BedLink** 是一套面向 Minecraft Bedrock 客户端的多人联机大厅系统，由两部分组成：

1. **BedLink 客户端模组（C++20 / LeviLamina Client）**：为客户端提供游戏内多人联机大厅界面与自定义信令路由能力，玩家无需添加 Xbox 好友、无需配置端口映射或公网 IP，即可将本地存档发布为公开/加密房间，或浏览并一键加入他人房间。
2. **BedLink 中心信令与大厅服务器（Go / WebSocket）**：维护在线房间列表、成员审批状态，并为房主与客机转发 WebRTC（NetherNet）建连信令（SDP / ICE Candidate），配合 STUN/TURN 解决 NAT 穿透问题。

### 1.1 核心目标

- **零破坏兼容**：仅接管 BedLink 房间对应的联机信令，原生 Xbox 好友联机、Realms 与第三方服务器完全透传不受影响。
- **复用原生传输栈**：直接利用 Bedrock 内置的 `NetherNet`（基于 `libwebrtc` 的 ICE/DTLS/SCTP DataChannel），不在模组中重复实现 UDP 虚拟网卡或打洞协议。
- **P2P 优先 + 中继兜底**：正常 NAT 环境下走客户端间直连（中心服零游戏流量压力），对称 NAT 环境下自动回落到中心服签发临时凭据的 TURN 中继。
- **随时可用的大厅 UI**：在主菜单与游戏局内均可打开大厅窗口管理房间、查看状态与诊断信息。

### 1.2 非目标（当前阶段不做）

- 不替代官方 Xbox 账户鉴权体系（仅在中心服授权的 BedLink 会话中放行 NetherNet 身份断言校验）。
- 不在中心信令服内承载游戏数据包转发（媒体/数据中继统一交由标准 `coturn` 承担）。
- 不在 Phase 1 强绑定 OreUI 内部私有界面布局，避免随游戏小版本频繁失效。

---

## 2. 总体架构与技术选型

### 2.1 传输层选型：复用 NetherNet + 双路信令路由器

Bedrock 客户端网络层已经内置了完整的 WebRTC 传输栈（`mc/deps/nether_net/*`），且信令通道被抽象为仅含两个虚函数的接口 `NetherNet::ISignalingInterface`：

```cpp
namespace NetherNet {
class ISignalingInterface {
public:
    virtual ~ISignalingInterface() = default;
    virtual Bedrock::Threading::Async<NetherNet::ESessionError>
    SendSignal(NetherNet::NetworkID from, NetherNet::NetworkID to, std::string const& signal) = 0;
    virtual Bedrock::PubSub::Subscription
    RegisterEventHandler(NetherNet::ISignalingEventHandler* handler) = 0;
};
}
```

基于此，BedLink 采用**双路信令路由器（Composite Signaling Router）**架构。接入点为 Transport 实现类 `NetherNet::SimpleNetworkInterfaceImpl::$SetSignalingInterface`：游戏每次为 Transport 设置信令接口时，BedLink 将原生接口包装为 `RoutedSignaling` 后再交给游戏。

- 当 `SendSignal(from, to, signal)` 的目标 `to`（`NetherNet::P2P::NetworkID`）命中本地 **BedLink 活跃房间/授权路由表** 时，将信令原样封装为 `signal.send` 经 WSS 发往 BedLink 中心信令服。
- 当 `to` 未命中路由表时，原样转发给被包装的原生信令接口（通常为 `SignalingService::Channel`）。
- 当中心服下发 `signal.deliver` 时，路由器构造 `NetherNet::SignalingEvents::MessageReceived`，回调给该 Transport 经 `RegisterEventHandler` 注册的 `NetherNet::ISignalingEventHandler::OnSignalingEvent(...)`，交回给 Bedrock 原生 WebRTC 状态机完成握手。
- 若 Transport 从未被设置原生信令接口（离线 / 未登录 Xbox），路由器主动调用 `transport->SetSignalingInterface(nullptr)`，经同一 Hook 注入仅走 BedLink 的 `RoutedSignaling`。

> 选择包装 `SetSignalingInterface` 而非直接 Hook `SignalingService::Channel::$SendSignal`：前者按 Transport 粒度绑定本地 ID 与事件处理器，回注时无需猜测对应关系；且不依赖 `SignalingService` 是否被创建（离线场景）。

### 2.2 系统拓扑图

```text
+---------------------------------------+                +---------------------------------------+
|           房主客户端 (BedLink)          |                |           客机客户端 (BedLink)          |
|  Local ServerInstance                 |                |  Lobby Overlay UI (DX11/12 + ImGui)   |
|   ├─ NetherNetServerLocator (采集元数据) |                |   └─ INetworkGameConnector            |
|   └─ ServerNetherNetConnector         |                |        └─ ClientNetherNetConnector    |
|        └─ INetherNetTransportInterface|                |             └─ INetherNetTransport    |
|             └─ SignalingRouter        |                |                  └─ SignalingRouter   |
+-------------------+-------------------+                +-------------------+-------------------+
                    |  WSS (房间管理 / 授权 / SDP+ICE 信令)                    |
                    +---------------------------+  +-------------------------+
                                                v  v
                                  +------------------------------+
                                  |  BedLink 中心信令与大厅服务器  |
                                  |   (Go + WSS + RoomHub)       |
                                  +--------------+---------------+
                                                 | 签发短期 HMAC TURN 凭据
                                                 v
                                       +--------------------+
                                       |  STUN / coturn中继  |
                                       +--------------------+
                    |<========= WebRTC DataChannel (P2P直连 / TURN中继) =========>|
```

### 2.3 大厅 UI 选型：ImGui Overlay 主入口 + 原生 PlayScreen 可选增强

LeviLamina 提供的 `ll::ui::CustomForm` 与 `ll::ui::ScreenSession` 强依赖 `Player&` 且必须在服务端线程操作，无法在主菜单（尚未进入任何世界）展示。

- **主入口（Phase 2）**：通过 Hook `IDXGISwapChain::Present`（兼容 DX12 / DX11）叠加 ImGui 大厅窗口，使用 `ll::event::input::KeyInputEvent` 与 `MouseInputEvent` 绑定热键（默认 `F8`）并在窗口打开时拦截键鼠穿透。
- **原生列表增强（Phase 4 可选）**：Hook `PlayScreenModel::_populateNetworkWorlds()` 与 `_startRemoteNetworkWorld()`，将中心服房间同步映射到 `mLANNetworkWorldList`，支持从原生 Play 界面直接点选加入。

---

## 3. 核心交互时序

```text
房主客户端                    BedLink 中心信令服                    客机客户端
    |                                |                                |
    |--- WSS Connect + hello ------->|                                |
    |<-- welcome (stunServers) ------|                                |
    |                                |<------- WSS Connect + hello ---|
    |                                |------- welcome + room.list --->|
    |
    | [房主进入本地世界，开启多人/LAN]
    |--- room.create --------------->|
    |<-- room.created (roomId) ------|
    |                                |------- room.delta (upsert) --->|
    |
    |                                |<------ room.join_request ------| [客机选择房间]
    |                                | [校验密码 / 人数 / 协议版本]
    |                                | [签发短期 TURN 凭据 (TTL 10m)]
    |<-- room.peer_authorized -------|------- room.join_approved ----->|
    | [加入客机白名单 + SetRelayConfig]| [加入房主路由 + SetRelayConfig]  |
    |                                | [主线程调用 joinRemoteServer...] |
    |
    |<== signal.deliver <============|======== signal.send (Offer) ===|
    |=== signal.send (Answer) ======>|=======> signal.deliver =======>|
    |<== signal (ICE Candidates) ===>|=======> signal (ICE) =========>|
    |
    |<================= WebRTC ICE 打洞成功 / TURN 中继建连 ===========>|
    |<================= Bedrock 原生 Login / StartGame 握手 ============>|
    |
    |--- room.update (人数+1) ------>|------- room.delta (upsert) --->|
    |
    | [房主退出存档]
    |--- room.close ---------------->|------- room.delta (remove) --->|
```

---

## 4. 客户端模组详细设计

### 4.1 工程构建改造（已完成）

- [xmake.lua](../xmake.lua)：目标名 `BedLink`，`target_type` 默认 `client`（定义 `LL_PLAT_C`）；客户端依赖固定为 `add_requires("levilamina 26.60.14", {configs = {target_type = "client"}})`。
- 链接 Windows 系统库：`winhttp`（原生 WSS 客户端，无需引入 OpenSSL/Boost.Beast 重依赖）、`d3d12` / `d3d11` / `dxgi`（Phase 2 Overlay 渲染）。
- C++ 命名空间统一为 `bedlink`，网络层位于 `bedlink::network`。
- `tooth.json` 仅保留客户端变体（`label: ""`，依赖 `github.com/LiteLDev/LeviLamina#client`），资产为 `BedLink-client-windows-x64.zip`，安装到 `mods/BedLink/`；CI 构建矩阵仅保留 `client`。
- 复用当前 xmake 已引入的 `nlohmann_json`、`fmt`、`concurrentqueue`（无锁跨线程队列）与工程内置的 `Reflectable` 配置系统、`I18n` 多语言系统。

> **待定**：`tooth.json` 的 LeviLamina 依赖范围目前为 `26.60.*`，会允许安装缺少所需导出符号的 26.60.13 及更早版本，需收紧下限至 26.60.14。

### 4.2 客户端配置设计 (`config.jsonc` / `src/Config/Config.h`)

```jsonc
{
    "version": 1,
    "logLevel": "Info",
    "language": "zh_CN",

    // 中心信令服务器 WebSocket 地址（支持 ws:// 或 wss://）
    "signalingUrl": "wss://lobby.example.com/ws",

    // 是否在游戏启动后自动连接中心服
    "autoConnect": true,

    // 断线自动重连基础间隔（毫秒，采用指数退避上限 30s）
    "reconnectBaseMs": 2000,

    // 打开/关闭大厅界面热键（Windows VK 码，默认 0x77 = F8）
    "toggleHotkeyVk": 119,

    // 默认房主最大人数与区域标签
    "defaultMaxPlayers": 8,
    "defaultRegion": "CN",

    // 额外本地兜底 STUN 列表（中心服未下发时使用）
    "fallbackStunServers": [
        "stun:stun.miwifi.com:3478",
        "stun:stun.cloudflare.com:3478"
    ]
}
```

### 4.3 关键 Hook 点与源码依据

以下目标均已对照 `levilamina 26.60.14` **client** 包头文件核实（“可用性”列为该版本标记；`MCNAPI` 表示无导出符号，不可调用或 Hook）：

| 模块 | 目标类 / 符号 | 头文件位置 | 可用性 | 职责 | 线程上下文 | 状态 |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| Transport 捕获 | `NetherNetTransportFactory::$createTransport` | `mc/network/NetherNetTransportFactory.h` | MCAPI | 记录新建 `INetherNetTransportInterface*` 与本地 `NetherNet::NetworkID`；包装返回值 deleter，析构前摘除绑定 | 网络/主线程 | 已实现 |
| 信令接管 | `NetherNet::SimpleNetworkInterfaceImpl::$SetSignalingInterface` | `mc/deps/nether_net/SimpleNetworkInterfaceImpl.h` | MCAPI | 将游戏设置的原生 `ISignalingInterface` 包装为 `RoutedSignaling` 后再交给 Transport | 网络/主线程 | 已实现 |
| 房主开档捕获 | `ServerNetherNetConnector::$host`<br>`ServerNetherNetConnector::$disconnect` | `mc/network/ServerNetherNetConnector.h` | MCAPI | `$host` 成功后读取基类 `NetherNetConnector::mNetworkID` 记录托管 ID；`$disconnect` 清除并（后续）触发 `room.close` | 服务端/网络线程 | 已实现（未接 `room.close`） |
| 房主断言放行 | `ServerNetherNetConnector::$OnSessionRequested` | `mc/network/ServerNetherNetConnector.h` | MCAPI | 远端 ID 在已授权客机表中时直接返回完成态 `Async<bool>(true)`；否则 `origin(...)` | NetherNet 回调线程 | 已实现 |
| 客机断言放行 | `ClientNetherNetConnector::$OnSessionResponse` | `mc/network/ClientNetherNetConnector.h` | MCAPI | 远端 ID 为当前入房目标时直接返回 `Async<bool>(true)`；否则 `origin(...)` | NetherNet 回调线程 | 已实现 |
| 房主世界元数据 | `NetherNetServerLocator::$startAnnouncingServer(playerName, worldName, gameType, numPlayers, maxNumPlayers, …)` | `mc/network/NetherNetServerLocator.h` | MCAPI | 采集世界名、玩家名、模式与人数，驱动 `room.update` | 服务端线程 | Phase 2 |
| 客机入房 | `MinecraftGame::$joinRemoteServerWithAddress`（经 `INetworkGameConnector` 虚调用） | `mc/client/game/MinecraftGame.h`<br>`mc/client/game/INetworkGameConnector.h` | MCAPI | 主线程发起 NetherNet 入房 | 客户端主线程 | 待实现 |
| 连接信息构造 | `Social::GameConnectionInfo(ConnectionType, NetworkID const&)` | `mc/network/GameConnectionInfo.h` | MCAPI | 构造指向房主 NetherNet ID 的连接信息 | 客户端主线程 | 待实现 |
| ID 映射（备选） | `SignalingService::addNetworkIdMapping` | `mc/network/services/signaling/SignalingService.h` | MCAPI | 若入房分支要求 PlayerMessaging ID 映射时使用 | — | 视实测 |
| STUN/TURN 注入 | `INetherNetTransportInterface::SetRelayConfig`（纯虚，经 Transport 指针虚调用）；`SimpleNetworkInterfaceImpl::$SetRelayConfig` 亦为 MCAPI | `mc/deps/nether_net/INetherNetTransportInterface.h`<br>`mc/deps/nether_net/StunRelayServer.h` | 可调用 | 建连前注入 `std::vector<StunRelayServer>`（`mUri` / `mUsername` / `mPassword`） | 主线程/网络线程 | 待实现 |
| 生命周期事件 | `ClientExitLevelEvent`、`ClientCancelJoinLevelEvent`、`ClientStartJoinLevelEvent`、`ClientJoinLevelEvent`、`ServerStoppingEvent` | `ll/api/event/client/*`<br>`ll/api/event/server/*` | LL API | 清理房间注册、过期路由与入房状态；更新入房进度 | 客户端/服务端线程 | 待实现 |

#### 4.3.1 版本符号差异记录

`levilamina 26.60.13` client 包中，上表 NetherNet 相关目标**全部为 `MCNAPI`**（不可用）；`26.60.14` 起改为 `MCAPI`（`mc/` 全量可用函数 6994 → 7158）。因此 BedLink 最低要求 LeviLamina 26.60.14 客户端包。仍为 `MCNAPI` 的相关符号：

- `NetherNetTransportFactory::$vftable`、`ClientNetherNetConnector` 的 4 个 `$vftable*`（不可做虚表 Hook，不影响 `$` thunk Hook）。
- `ClientNetherNetConnector::$OnSessionRequested`、`SimpleNetworkInterfaceImpl` 的 LAN 相关虚函数。
- `ClientInstance::$setGameConnectionInfo` / `$getGameConnectionInfo`。

#### 4.3.2 链接补丁（游戏未导出、由模组自行定义）

| 符号 | 原因 | 位置 |
| :--- | :--- | :--- |
| `Bedrock::PubSub::Subscription::Subscription()` | 游戏内联无符号；无原生信令通道时 `RegisterEventHandler` 需返回空订阅 | `src/network/SignalingRouter.cpp` |
| `Bedrock::Threading::AsyncBase::getAsyncDiagnosticInfo() const` | 模组构造 `IAsyncResult` 派生类时生成 `AsyncBase` 基类虚表并引用该符号；`ReadyAsyncResult` 已覆写，仅占位 | `src/network/AsyncUtil.cpp` |

`NetherNet::SignalingEvents::MessageReceived` 与 `NetherNet::NetworkID` 的默认构造函数同样未导出，回注信令时使用内存布局一致的 `MessageReceivedLayout`（`std::variant<monostate, P2P::NetworkID, Realms::NetworkID>` + 两个 `std::string`）并以 `static_assert` 校验大小与偏移（24 / 56 / 88 字节）。

### 4.4 双路信令路由器 (`SignalingRouter`) 设计

实现位于 `src/network/SignalingRouter.h/.cpp`（单例 `bedlink::network::SignalingRouter`）与 `src/network/NetherNetHooks.cpp`。

#### 4.4.1 组件

```cpp
// 每个 Transport 一条绑定，键为 INetherNetTransportInterface*
struct TransportBinding {
    std::optional<uint64_t>        localId;    // 来自 $createTransport 的 id（仅 P2P）
    std::weak_ptr<RoutedSignaling> signaling;  // 当前生效的包装信令接口
};

// 包装单个 Transport 的信令接口
class RoutedSignaling final : public NetherNet::ISignalingInterface {
    SignalingRouter&                                mRouter;
    std::shared_ptr<NetherNet::ISignalingInterface> mNative;   // 可为空（离线注入）
    std::recursive_mutex                            mHandlerMutex;
    NetherNet::ISignalingEventHandler*              mHandler = nullptr;
};
```

对外接口（供后续 `LobbyClient` 调用）：

| 接口 | 用途 |
| :--- | :--- |
| `setOutboundSink(std::function<bool(uint64_t from, uint64_t to, std::string const& data)>)` | 注册出站通道（`LobbyClient` 封装为 `signal.send`）；返回 `false` 表示中心服未连接 |
| `authorizeGuest(guestId, ttl)` / `revokeGuest(guestId)` | 房主侧：处理 `room.peer_authorized` / 踢人 / 过期 |
| `setJoinTarget(hostId)` / `clearJoinTarget()` | 客机侧：处理 `room.join_approved` / 退房 / 取消入房 |
| `clearRoutes()` | 断线或退出世界时清空全部路由 |
| `deliver(from, to, data, messageId)` | 回注中心服 `signal.deliver` |
| `getHostingNetworkId()`（`NetherNetHooks.h`） | 读取本地世界当前托管 ID，供 `room.create` 填写 `hostNetherNetId` |

#### 4.4.2 核心规则

1. **绑定建立**：`$createTransport` Hook 在 `origin` 返回后登记 `localId`；`$SetSignalingInterface` Hook 为该 Transport 新建 `RoutedSignaling` 并替换绑定中的旧包装（旧包装 `detach()`）。所有原生信令接口都会被包装，未命中路由时完全透传。
2. **对象销毁清理**：`$createTransport` 将返回值的 deleter（`std::function<void(INetherNetTransportInterface*)>`）替换为“先 `onTransportDestroyed()` 摘除绑定并 `detach()`，再调用原 deleter”的包装，杜绝悬空指针。
3. **路由表**（`std::shared_mutex` 保护）：
   - `mAuthorizedGuests`（房主侧）：`unordered_map<uint64_t, steady_clock::time_point>`，客机 ID → 授权过期时间，过期视为未授权。
   - `mJoinTarget`（客机侧）：`std::optional<uint64_t>`，当前入房目标房主 ID。`roomId` 由 `LobbyClient` 自行维护，路由器不感知。
4. **发送分流**（`RoutedSignaling::SendSignal`）：
   - 用 `toP2PId()`（对 `NetworkID` 的 `std::variant` 基类 `std::get_if<P2P::NetworkID>`）提取 64 位 ID；Realms / 空 ID 一律透传。
   - 命中路由表：同步调用出站回调，立即返回完成态 `Async<ESessionError>`：成功为 `ESessionErrorNone`，未连接为 `ESessionErrorSignalingFailedToSend`。
   - 未命中：调用 `mNative->SendSignal(...)`；无原生通道时返回 `ESessionErrorNoSignalingChannel`。
5. **事件处理器**：`RegisterEventHandler(handler)` 记录 handler 后转发给原生接口并返回其 `Subscription`；无原生接口时返回空 `Subscription`。
6. **接收回注**（`deliver`）：按 `localId == to` 查找绑定；若该 Transport 尚无包装信令，先执行离线注入；随后在持 `mHandlerMutex` 的情况下构造 `MessageReceivedLayout{P2P::NetworkID{from}, data, messageId}` 并调用 `handler->OnSignalingEvent(...)`。持锁回调保证 `detach()` 返回后不再访问已销毁的处理器；使用递归锁以防游戏在回调内同线程重入。
7. **离线注入**（`ensureSignaling`）：当 Transport 未观察到任何 `SetSignalingInterface` 调用时，主动调用 `transport->SetSignalingInterface(nullptr)`，经 Hook 包装为无原生通道的 `RoutedSignaling`。触发时机：
   - `$createTransport` 时已存在 BedLink 路由（例如客机已设置入房目标）；
   - `deliver` 时目标 Transport 尚无包装信令（例如房主收到首条 Offer）。
8. **锁顺序**：调用游戏函数（`SetSignalingInterface`、`OnSignalingEvent`、原生 `SendSignal`）前释放 `mBindingMutex` 与路由锁，避免经 Hook 重入时死锁。

#### 4.4.3 辅助：完成态 Async

`src/network/AsyncUtil.h` 提供 `ReadyAsyncResult<T>`（实现 `IAsyncResult<T>`：`getStatus()` 恒为 `Completed`，`addOnComplete` 立即回调）与 `makeReadyAsync<T>(value)`，用于 `SendSignal`、`OnSessionRequested`、`OnSessionResponse` Hook 直接向游戏返回结果。游戏侧 `Bedrock::Threading::Async<T>` 仅含 `std::shared_ptr<IAsyncResult<T>> mResult`。

### 4.5 客机一键入房链路 (`WorldJoiner`)

客机收到 `room.join_approved` 后，不能在 WinHTTP I/O 线程直接操作游戏引擎，必须经 `ll::thread::ClientThreadExecutor::getDefault().execute(...)` 切回客户端主线程：

0. **先设置路由**：在切线程前调用 `SignalingRouter::setJoinTarget(hostNetherNetId)`，并（Phase 3）准备 TURN 配置。这样客机 Transport 在 `$createTransport` 时即可按需完成离线信令注入，且 `$OnSessionResponse` 能识别目标房主。
1. 通过 `ll::service::bedrock::getClientInstance()`（`ll/api/service/TargetedBedrock.h`，返回 `optional_ref<ClientInstance>`）获取 `ClientInstance`。若为空或玩家已在另一存档中，给出状态提示（或先退出当前世界）。
2. 经 `client.getMinecraftGame_DEPRECATED()`（MCFOLD）获取 `IMinecraftGame&`（其公有继承 `INetworkGameConnector`）。
3. 构造连接信息：
   - `NetherNet::NetworkID hostId`：其默认构造函数未导出，需以 `NetherNet::P2P::NetworkID{hostNetherNetId}` 构造 `std::variant` 基类后按布局复用（同 §4.3.2 的做法），或经 MCAPI `NetworkID(std::string const&)` 从字符串构造（格式待实测）。
   - `Social::GameConnectionInfo connInfo(Social::ConnectionType::WebSocketsWebRTCSignaling, hostId)`（头文件 `mc/network/GameConnectionInfo.h`）。
4. 调用 `joinRemoteServerWithAddress(Social::GameConnectionInfo gameConnection, std::string const& serverName, std::string const& worldName, NetworkType networkTypeOverride, std::shared_ptr<bool> userCancelled, PlayerJoinWorldContext context)`。
5. 同步监听 `ClientStartJoinLevelEvent`、`ClientJoinLevelEvent`、`ClientCancelJoinLevelEvent`、`ClientExitLevelEvent` 更新大厅连接进度与失败反馈；取消或失败时 `clearJoinTarget()` 并发送 `room.leave`。

> **注意**：`ConnectionType` 在 `mc/network/ConnectionType.h` 中同时存在 `WebSocketsWebRTCSignaling = 3` 与 `WebSocketsWebRTCJsonRpcSignaling = 7`（另有 `LANWebRTCSignaling = 4`）。具体选用哪一种以及是否需要同时调用 `SignalingService::addNetworkIdMapping`，需在 Phase 1 实机调试时按 26.60.14 的 `ClientNetherNetConnector::$connect` 分支最终确认。

### 4.6 房主开档前提处理

当玩家打开一个本地单人存档时，如果该世界未开启“多人游戏 / 局域网玩家可见”，内置 `ServerInstance` 可能不会启动 `ServerNetherNetConnector`。

- **检测机制**：`NetherNetHooks` 中的 `ServerHostHook` / `ServerDisconnectHook` 维护原子变量 `gHostingId`（0 表示未托管），对外暴露 `bedlink::network::getHostingNetworkId()`。
- **交互引导**：大厅“创建房间”面板实时显示本地联机宿主状态；若未开启多人游戏，禁用创建按钮并提示玩家在世界设置中开启“多人游戏”后重新进入存档。

### 4.7 线程模型与并发安全

| 线程 | 负责模块 | 跨线程通信方式 |
| :--- | :--- | :--- |
| WinHTTP I/O 线程 | `WsClient` 建连、收发帧、心跳、指数退避重连 | 收包解析后推入 `moodycamel::ConcurrentQueue` / 回调加锁状态快照 |
| 客户端主线程 | `WorldJoiner` 入房、读取 `ClientInstance`、订阅客户端事件 | `ClientThreadExecutor::getDefault().execute(...)` |
| 渲染线程 (`Present`) | ImGui Overlay 绘制 | 仅读取只读房间快照（双缓冲或轻量 `std::mutex` 拷贝），UI 按钮操作投递至 `LobbyClient` 任务队列 |
| NetherNet 内部线程 | `RoutedSignaling::SendSignal`、`OnSessionRequested`、`OnSessionResponse` | 只访问带 `std::shared_mutex` 保护的路由/白名单表；出站回调仅把帧投入 `WsClient` 发送队列，严禁阻塞 I/O |
| WinHTTP I/O 线程（回注） | `SignalingRouter::deliver` → `OnSignalingEvent` | 持 `RoutedSignaling::mHandlerMutex`（递归锁）回调；与 Transport 析构前的 `detach()` 互斥 |

锁清单（`SignalingRouter`）：

| 锁 | 类型 | 保护对象 |
| :--- | :--- | :--- |
| `mRouteMutex` | `std::shared_mutex` | `mAuthorizedGuests`、`mJoinTarget` |
| `mSinkMutex` | `std::mutex` | `mOutboundSink`（调用前复制，回调在锁外执行） |
| `mBindingMutex` | `std::mutex` | `mBindings`（调用游戏函数前释放） |
| `RoutedSignaling::mHandlerMutex` | `std::recursive_mutex` | `mHandler` 及回注调用 |

### 4.8 大厅 Overlay UI 设计（Phase 2）

- **热键切换**：默认 `F8`（可在 `config.jsonc` 修改），支持主菜单与游戏内随时呼出。
- **输入拦截**：窗口可见时，在 `KeyInputEvent` 与 `MouseInputEvent` 中转发事件给 ImGui 并 `cancel()` 原生事件（除 `F8` 与 `ESC` 关闭窗口外），避免点击大厅时误触游戏画面或菜单。
- **页面分区**：
  1. **顶部连接栏**：中心服地址、连接状态灯、RTT 延迟、重连/断开按钮、当前客户端协议版本号。
  2. **大厅房间列表 Tab**：搜索框、仅看版本匹配/有空位/无密码筛选器；列表展示房间名、世界名、房主名、游戏模式、人数（`cur/max`）、加密锁图标、区域标签、延迟与“加入”按钮（加密房弹出密码输入框）。
  3. **我的房间（房主）Tab**：显示本地世界宿主状态；填写房间名、密码（可选）、最大人数、标签后一键发布/关闭；实时展示当前已授权接入的客机列表并支持踢出/关闭房间。
  4. **网络诊断 Tab**：显示本地 `NetherNet::NetworkID`、中心服下发的 STUN/TURN 列表、最近 20 条信令/ICE 状态日志，便于排查 NAT 穿透问题。

---

## 5. 中心信令与大厅服务器设计（Go）

### 5.1 架构与组件划分

采用 Go 单二进制服务（`gorilla/websocket` 或 `coder/websocket`），初期全内存状态即可轻松支撑数千并发房间，零外部数据库依赖：

- **`Hub`**：维护 `sessions map[string]*ClientSession` 与 `netherIdIndex map[uint64]*ClientSession`（按连接维度隔离），负责连接注册、注销与全局广播。
- **`RoomRegistry`**：维护 `rooms map[string]*Room`，负责建房、更新、关闭、超时回收（心跳超 15s 自动清理并广播 `room.delta(remove)`）。
- **`AuthzTable`**：记录每个房间的合法客机授权关系 `(roomId, guestSessionId, guestNetherNetId, expireAt)`，供信令转发前做强校验。
- **`TurnCredentialIssuer`**：按 RFC/coturn `use-auth-secret` 规范动态生成临时 TURN 用户名与密码。

### 5.2 核心数据模型

```go
type Room struct {
    RoomID          string    `json:"roomId"`
    RoomName        string    `json:"roomName"`
    WorldName       string    `json:"worldName"`
    HostSessionID   string    `json:"-"`
    HostName        string    `json:"hostName"`
    HostNetherNetID uint64    `json:"hostNetherNetId"` // 仅在 join_approved 时下发，列表可脱敏
    GameMode        string    `json:"gameMode"`
    MCVersion       string    `json:"mcVersion"`
    ProtocolVersion int       `json:"protocolVersion"`
    CurrentPlayers  int       `json:"currentPlayers"`
    MaxPlayers      int       `json:"maxPlayers"`
    HasPassword     bool      `json:"hasPassword"`
    PasswordHash    string    `json:"-"`               // bcrypt / argon2id
    Region          string    `json:"region"`
    Tags            []string  `json:"tags"`
    State           string    `json:"state"`           // open / full / closing
    CreatedAt       time.Time `json:"createdAt"`
    LastHeartbeatAt time.Time `json:"-"`
}
```

### 5.3 WebSocket 协议规范

所有消息采用 UTF-8 JSON 文本帧，统一信封格式：

```json
{
  "type": "room.create",
  "reqId": "c-1001",
  "ts": 1765190400000,
  "payload": {}
}
```

服务端对带 `reqId` 的请求均返回对应响应（成功类型或 `error`）：

```json
{
  "type": "error",
  "reqId": "c-1001",
  "payload": {
    "code": "ROOM_PASSWORD_INVALID",
    "message": "房间密码错误"
  }
}
```

#### 消息类型全表

| 方向 | `type` | `payload` 关键字段 | 说明 |
| :--- | :--- | :--- | :--- |
| C → S | `hello` | `modVersion`, `mcVersion`, `protocolVersion`, `playerName`, `clientNetherNetId` | 连接后首包握手，未握手前拒绝其他消息 |
| S → C | `welcome` | `sessionId`, `heartbeatIntervalMs`, `stunServers[]`, `serverNotice?` | 握手成功并下发公共 STUN 配置 |
| C → S | `ping` | `clientTs` | 心跳保活（建议每 5s 发送一次） |
| S → C | `pong` | `clientTs`, `serverTs` | 回显时间戳供客户端计算 RTT |
| C → S | `room.list` | `filter?: { protocolVersion?, keyword?, region? }` | 主动拉取当前房间快照 |
| S → C | `room.snapshot` | `rooms: RoomSummary[]` | 返回房间列表（不含密码与敏感主机 ID） |
| S → C | `room.delta` | `op: "upsert" / "remove"`, `room?`, `roomId` | 房间增删改增量推送 |
| C → S | `room.create` | `roomName`, `worldName`, `gameMode`, `maxPlayers`, `password?`, `region`, `tags[]`, `hostNetherNetId` | 房主发布房间（单会话同时仅允许 1 个活跃房间） |
| S → C | `room.created` | `roomId`, `room` | 返回房间 ID 与服务端确认信息 |
| C → S | `room.update` | `roomId`, `currentPlayers`, `maxPlayers`, `state` | 房主同步人数或状态变更 |
| C → S | `room.close` | `roomId` | 房主主动关闭房间 |
| C → S | `room.join_request` | `roomId`, `password?`, `guestNetherNetId`, `protocolVersion` | 客机申请加入指定房间 |
| S → Host | `room.peer_authorized` | `roomId`, `guestNetherNetId`, `guestName`, `iceServers[]`, `ttlSec` | 通知房主将该客机加入断言白名单并更新中继配置 |
| S → Guest | `room.join_approved` | `roomId`, `hostNetherNetId`, `roomName`, `worldName`, `iceServers[]`, `ttlSec` | 通知客机开始执行 `joinRemoteServerWithAddress` |
| C → S | `room.leave` | `roomId` | 客机退房或取消加入，服务端撤销该客机信令授权 |
| C → S | `signal.send` | `roomId`, `from`, `to`, `messageId`, `data` | 发送 NetherNet 原始信令字符串（SDP Offer/Answer、ICE Candidate 等） |
| S → C | `signal.deliver` | `roomId`, `from`, `to`, `messageId`, `data` | 服务端鉴权后投递给对端客户端 |

#### 标准错误码

- `HANDSHAKE_REQUIRED`：未完成 `hello` 握手。
- `PROTOCOL_MISMATCH`：客机与房主游戏协议版本不兼容。
- `ROOM_NOT_FOUND`：房间不存在或已关闭。
- `ROOM_FULL`：房间人数已满。
- `ROOM_PASSWORD_INVALID`：密码错误。
- `HOST_ALREADY_ACTIVE`：当前连接已存在活跃房间。
- `SIGNAL_UNAUTHORIZED`：发送方与接收方不存在有效的同房授权关系。
- `RATE_LIMITED`：触发请求频率限制。

### 5.4 STUN / TURN（coturn）临时凭据方案

为防止公网 TURN 节点被盗刷流量，服务端采用 coturn 的 `use-auth-secret`（TURN REST API）机制：

1. 在 `room.join_approved` / `room.peer_authorized` 时生成过期时间戳：`expiry = now + 600`（10 分钟）。
2. 构造用户名：`username = fmt.Sprintf("%d:%s", expiry, sessionId)`。
3. 计算密码：`password = base64(HMAC-SHA1(staticAuthSecret, username))`。
4. 下发 `iceServers` 数组（含 `stun:...`、`turn:...?transport=udp`、`turn:...?transport=tcp`），客户端转换为 `std::vector<NetherNet::StunRelayServer>` 调用 `SetRelayConfig`。

### 5.5 安全与防滥用措施

- **严格信令隔离**：仅当 `(roomId, from, to)` 对应房主与已审批客机时才允许转发 `signal.send`；单条信令载荷限制最大 `64 KB`。
- **主机 ID 脱敏**：`room.snapshot` / `room.delta` 不直接暴露 `hostNetherNetId`，仅在通过密码与满员校验后的 `room.join_approved` 中下发。
- **限流保护**：按 IP / Session 对 `room.create`、`room.join_request`（尤其密码房防爆破）、`signal.send` 实施令牌桶限流。
- **连接保活与回收**：WebSocket 读超时 15 秒；客户端断线后立即摘除其创建的房间并清理所有关联授权记录。

---

## 6. 仓库目录规划

```text
BedLink/
├── xmake.lua                        # 客户端模组构建脚本（默认 target_type=client）
├── manifest.json                    # LeviLamina 客户端模组清单
├── tooth.json                       # lip 分发包配置
├── config.jsonc                     # 默认客户端配置模板
├── docs/
│   └── DESIGN.md                    # 本设计文档
├── lang/
│   ├── zh_CN.json
│   └── en_US.json
├── src/
│   ├── mod/
│   │   ├── Entry.h / Entry.cpp      # 模组生命周期（load/enable/disable/unload）
│   │   ├── Global.h                 # 全局 logger / config 引用
│   │   └── MemoryOperators.cpp
│   ├── Config/                      # Reflectable JSONC 配置管理（复用现有实现）
│   ├── I18n/                        # 多语言支持（复用现有实现）
│   ├── signaling/
│   │   ├── WsClient.h / .cpp        # WinHTTP WSS 客户端（独立线程 + 心跳 + 自动重连）
│   │   ├── Protocol.h / .cpp        # JSON 协议结构体与序列化（nlohmann_json）
│   │   └── LobbyClient.h / .cpp     # 中心服会话状态机、房间快照、开房/入房编排
│   ├── network/
│   │   ├── AsyncUtil.h / .cpp       # 完成态 Async<T> 与 AsyncBase 链接补丁        [已实现]
│   │   ├── SignalingRouter.h / .cpp # 双路信令路由、RoutedSignaling 与 Transport 绑定 [已实现]
│   │   ├── NetherNetHooks.h / .cpp  # TransportFactory / SetSignalingInterface / Connector Hook [已实现]
│   │   └── WorldJoiner.h / .cpp     # 主线程入房封装（INetworkGameConnector）
│   └── ui/
│       ├── RenderHook.h / .cpp      # DX11/DX12 Present Hook 与 ImGui 生命周期
│       ├── InputHook.h / .cpp       # 热键切换与输入事件拦截
│       └── LobbyWindow.h / .cpp     # 大厅主窗口、建房面板与网络诊断页
└── server/                          # 中心信令与大厅服务器（Go 独立模块）
    ├── go.mod
    ├── cmd/bedlink-server/main.go
    ├── internal/
    │   ├── config/config.go         # 监听、TLS、STUN/TURN Secret、限流配置
    │   ├── protocol/messages.go     # 协议结构体与错误码定义
    │   ├── turn/credentials.go      # coturn HMAC-SHA1 临时凭据签发
    │   └── hub/
    │       ├── hub.go               # Session 管理与广播
    │       ├── room.go              # 房间注册表与心跳回收
    │       └── router.go            # 入房审批与信令鉴权转发
    └── deploy/
        ├── docker-compose.yml       # bedlink-server + coturn 部署编排
        └── turnserver.conf          # coturn 推荐配置模板
```

---

## 7. 关键风险与 Phase 1 实机核验清单

| # | 项目 | 状态 | 说明 |
| :--- | :--- | :--- | :--- |
| 1 | 头文件版本一致性 | **已核验** | 26.60.13 client 全部目标为 `MCNAPI`，26.60.14 client 均为 `MCAPI`（见 §4.3.1）。升级 LeviLamina 时需重新核对 §4.3 表格。 |
| 2 | 未登录 Xbox 账号场景 | 已缓解，待实测 | 代码已实现离线注入（§4.4.2 第 7 条）。待确认：离线时 `SignalingService::Channel` 是否创建；`ClientNetherNetConnector::$connect` 的 `IIdentityAssertionGenerator` 是否为空；以及为空时 `OpenSessionWithUser` 能否继续。 |
| 3 | `ConnectionType` 分支匹配 | 待实测 | 确认传入 `WebSocketsWebRTCSignaling`（3）还是 `WebSocketsWebRTCJsonRpcSignaling`（7）时，底层才会进入 `ClientNetherNetConnector` 并触发 `SendSignal`。 |
| 4 | Trickle ICE 行为 | 待实测 | 核实房主与客机的 `disableTrickleIce` 默认标志是否一致，以及 `CANDIDATEADD` 经中心服转发后能否被对端 `PeerConnectionNegotiator` 正确消费。 |
| 5 | DX12/DX11 渲染 Hook 稳定性 | Phase 2 | 确认渲染后端及 `ResizeBuffers` 时 ImGui RenderTarget 的重建逻辑，防止切屏或最小化崩溃。 |
| 6 | 信令包装对原生联机的影响 | 待实测 | `$SetSignalingInterface` 会包装所有 Transport 的原生信令。需验证 Xbox 好友联机、Realms 未受影响：未命中路由时完全透传，且 `RegisterEventHandler` 返回原生订阅。 |
| 7 | 断言放行后的登录握手 | 待实测 | `$OnSessionRequested` / `$OnSessionResponse` 直接返回 `true` 时跳过了原函数逻辑。需确认后续 Login / StartGame 是否依赖原函数保存的身份断言数据；如有依赖，改为先调用 `origin` 再覆盖结果。 |
| 8 | 离线注入覆盖原生通道 | 待实测 | 离线注入只在“未观察到 `SetSignalingInterface` 调用”时触发。若游戏在 Transport 构造时以其他途径设置了原生通道，注入会将其覆盖。需通过日志 `network.signaling_fallback` 观察触发频率。 |
| 9 | `deliver` 线程语义 | 待实测 | 回注在 WinHTTP I/O 线程直接调用 `OnSignalingEvent`。需确认该函数内部会投递到 RTC 线程；若要求特定线程，改为经 Transport 的执行队列投递。 |
| 10 | 模组卸载后的残留代码 | 已知限制 | 包装 deleter 与 `RoutedSignaling` 由游戏对象持有。模组卸载后这些代码地址会失效，因此 BedLink 不支持运行时热卸载，仅在游戏退出时卸载。 |

---

## 8. 分阶段实施路线图

### Phase 1：最小可联机闭环（MVP）
- [x] 改造 `xmake.lua` 为 `BedLink` 客户端目标（LeviLamina 26.60.14 client）并验证 `xmake build` 通过。
- [x] 新增客户端配置项（§4.2）与 `network.*` 多语言文案。
- [x] 实现 `SignalingRouter`（含 `RoutedSignaling`、离线注入、回注）与 `NetherNetHooks`（6 个 Hook），编译链接通过。
- [ ] 实现客户端 `WsClient`（WinHTTP WebSocket）、`Protocol`（§5.3 消息结构）、`LobbyClient`（接入 `setOutboundSink` / `deliver` / 路由表 / `getHostingNetworkId`）。
- [ ] 实现 `WorldJoiner`（§4.5）。
- [ ] 实现 Go 中心信令服基础版（`hello`、无密码建房/列表/入房、信令透传、公共 STUN 配置）。
- [ ] 暂用轻量调试触发方式（客户端命令或快捷键 + 日志）完成两台不同网络客户端的跨公网建连与进服验证，并逐项回填 §7 核验结果。

### Phase 2：游戏内大厅 Overlay 与完整房间管理
- 集成 DX12/DX11 `Present` Hook 与 ImGui 大厅 UI（房间列表、搜索筛选、密码房、房主建房与踢人面板、网络诊断页）。
- 接入 `NetherNetServerLocator` 实时人数同步与 `ClientExitLevelEvent` 自动清理。
- 完善 `zh_CN` / `en_US` 多语言文案与配置持久化。

### Phase 3：穿透增强与生产可用性
- 服务端接入 `coturn` 动态 TURN 凭据签发与 `docker-compose.yml` 一键部署脚本。
- 补齐服务端限流、密码哈希校验、异常断线恢复与客户端指数退避重连。

### Phase 4：原生体验增强（可选）
- 调研并接入 `PlayScreenModel` Hook，将 BedLink 房间同步展示在原生 Play 界面的局域网/网络世界列表中。
