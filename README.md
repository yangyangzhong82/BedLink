<div align="center">

<img src="icon.png" alt="BedLink" width="96" />

# BedLink

**Minecraft 基岩版联机大厅模组** —— 无需互加 Xbox 好友或端口映射，通过中心信令大厅分享并加入本地世界。

![Minecraft Bedrock](https://img.shields.io/badge/Minecraft_Bedrock-1.26.60.05-62B47A?style=flat-square)
![LeviLamina Client](https://img.shields.io/badge/LeviLamina_Client-%3E%3D26.60.14-4C8BF5?style=flat-square)
![Platform](https://img.shields.io/badge/Platform-Windows_x64-0078D6?style=flat-square)
![License](https://img.shields.io/badge/License-LGPL--3.0-blue?style=flat-square)

[快速开始](#快速开始) · [命令与配置](#命令与配置) · [常见问题](#常见问题) · [自建大厅服务端](#自建大厅服务端) · [相关文档](#相关文档)

</div>

---

## 核心特性

- **免加好友、免端口映射**：复用原版 NetherNet（WebRTC DataChannel），优先 IPv4 / IPv6 P2P 直连，打洞失败自动回退 TURN 中继。
- **原生界面集成**：融入原版 OreUI，在 **游戏 → 世界 → 联机大厅** 即可浏览房间、查看详情与在线玩家，或一键建房。
- **大厅掉线保活**：大厅短暂断连时保留已建立的游戏连接并在后台自动重连，房主仍在世界时自动尝试重新发布。
- **连接策略与诊断**：支持自动、优先直连、优先中继与诊断模式，内置 **大厅诊断** 快速定位连接问题。
- **轻量自建服务端**：Go 单文件运行，大厅仅转发少量信令、不走游戏流量；按需启用内置 TURN 或外部 coturn。
- **多语言界面**：内置简体中文、繁體中文与 English。

---

## 快速开始

> [!TIP]
> **已有大厅地址的玩家只需安装客户端模组。** 需要自行搭建大厅请看 [自建大厅服务端](#自建大厅服务端)。

### 环境要求

- **操作系统**：Windows x64
- **游戏版本**：Minecraft 基岩版 `1.26.60.05`
- **模组加载器**：LeviLamina Client `26.60.14` 及以上

### 1. 安装客户端

- **Lip 安装（推荐）**：
  ```powershell
  lip install github.com/yangyangzhong82/BedLink#client
  ```
- **手动安装**：将完整的 `BedLink` 文件夹放入游戏 `mods` 目录，确认存在 `mods/BedLink/BedLink.dll`，然后启动游戏。

### 2. 连接大厅

1. 打开 **游戏 → 世界 → 联机大厅**（首次使用会直接进入设置页，也可随时按 `F8` 打开快捷设置）。
2. 填入管理员提供的大厅地址（如 `wss://lobby.example.org/ws`，保留末尾的 `/ws`）。
3. 点击 **保存并连接**，状态变为 **已连接中心服** 即可。

### 3. 和朋友联机

- **房主**：进入已开启「多人游戏」的本地世界，打开 **设置 → 创建联机房间**，填写房间名并发布。联机期间保持世界运行，结束时在同一页面点击 **关闭房间**。
- **加入者**：在主菜单打开 **游戏 → 世界 → 联机大厅**，选择房间并点击 **加入**；点 **房间详情** 可查看版本与在线玩家。等待大厅批准时可点 **取消加入**，进入加载页后使用原版取消按钮。

> [!NOTE]
> - 房间**公开且无密码**，同一大厅内的其他玩家均可看到并加入；切换大厅会退出当前房间。
> - 大厅短暂掉线时不会中断进行中的游戏；若游戏连接本身也断开，请返回大厅重新加入。
> - 模组**不支持热卸载**，更新或卸载前请先完全退出游戏。

---

## 命令与配置

按 `F8` 可随时打开大厅快捷设置窗口；若游戏更新后界面入口未显示，可通过以下命令操作：

| 命令 | 说明 |
| :--- | :--- |
| `/bedlink` | 在自己托管的世界中打开联机操作菜单 |
| `/bedlink connect` | 手动连接大厅（关闭自动连接时使用） |
| `/bedlink list` | 查看已同步的房间 ID 与房间名 |
| `/bedlink create <房间名>` | 将当前已开启多人游戏的本地世界发布到大厅 |
| `/bedlink join <房间ID>` | 从主菜单加入指定房间 |
| `/bedlink leave` | 客机退出房间；房主执行时关闭房间 |
| `/bedlink settings` | 打开大厅快捷设置窗口 |

首次启动会自动生成 `mods/BedLink/config/config.jsonc`。大厅地址、自动连接和连接策略均可在游戏内 **大厅设置** 修改；全部配置项说明见 [配置文件详解](docs/USAGE.md#7-配置文件详解configjsonc)。

---

## 常见问题

| 现象 | 排查建议 |
| :--- | :--- |
| **大厅连不上** | 按 `F8` 核对地址、端口与末尾 `/ws`，打开 **大厅诊断** 查看最近一次错误。 |
| **看不到朋友的房间** | 确认双方连接的是同一个大厅，且房主已发布房间并保持世界运行。 |
| **能看到房间但进不去（超时 / 断开码 83）** | 核对游戏版本与房间空位，确认策略非 `directOnly`，检查防火墙与代理 TUN 网卡。详见 [故障排查](docs/USAGE.md#8-大厅诊断与常见问题排查) 或让管理员检查 [TURN 中继](server/deploy/README.md#embedded-turn)。 |
| **列表延迟与实际体验不同** | 列表延迟按双方到大厅的延迟之和估算，实际游戏数据可能走另一条直连或中继路径。 |

---

## 自建大厅服务端

仅需自建大厅的管理员运行 `bedlink-server`；世界存档仍由房主本地托管。Linux 服务器的完整 Docker / systemd 托管与 Nginx 反代教程见 [Linux 服务端部署指南](docs/SERVER_LINUX.md)。

1. 运行 `bedlink-server.exe`，首次启动会在同目录生成 `bedlink-server.json`，停止服务后编辑配置。
2. 按使用场景调整监听与访问方式：

| 使用场景 | 服务端设置 | 客户端地址示例 |
| :--- | :--- | :--- |
| **同一局域网** | 将 `listen` 设为 `:32030`，放行局域网 TCP `32030` | `ws://192.168.1.10:32030/ws` |
| **公网部署（推荐）** | 保留默认 `127.0.0.1:8080`，配合 [同机反向代理](server/deploy/README.md#nginx-反向代理) | `wss://lobby.example.org/ws` |

3. 重启服务，将完整客户端地址（含 `/ws`）分发给玩家。

> [!NOTE]
> - `:32030` 在双栈系统上同时监听 IPv4 与 IPv6；直填 IPv6 地址时需加方括号，如 `ws://[2001:db8::1]:32030/ws`。
> - **可选 TURN 中继**：大厅 WebSocket 不转发游戏数据；仅在 P2P 打洞失败时由 [内置 TURN 或外部 coturn](server/deploy/README.md) 双向转发（默认关闭，启用前请核对公网地址、UDP 端口与带宽上限）。不启用时仅下发 STUN，由房主侧原版 Azure TURN 兜底。
> - 常用启动参数：`-config <路径>`、`-listen`、`-stun`、`-healthcheck`。

---

## 从源码构建

仅在需要自行编译客户端或服务端时执行（需 `xmake` 与 Go `1.24+`）：

```powershell
# 构建客户端模组（bin/BedLink/）与 Windows 大厅服务端（bin/bedlink-server.exe）
xmake f -a x64 -m release -p windows --toolchain=clang-cl --target_type=client -y
xmake -y

# 直接从源码运行大厅服务端
cd server
go run ./cmd/bedlink-server -config bedlink-server.json
```

<details>
<summary>开发自检与回归脚本（点击展开）</summary>

在仓库根目录运行：

- `.\scripts\check-lobby.ps1` — 运行 Go 集成测试，验证建房、查房、入房、信令转发与断线清理。
- `.\scripts\check-oreui-injection.ps1` — 验证 OreUI 注入逻辑与中英文标签（需 `clang++` 与 Node.js，支持 `-BundlePath` 检查实包）。
- `.\scripts\check-room.ps1` — 模拟客机测试已发布房间（支持匿名握手、微软登录、模拟进房、活动/邀请测试及 `-relay` 中继测试；跨网 VPS 构建可用 `.\scripts\build-check-room-windows.ps1`）。

</details>

---

## 相关文档

| 文档 | 内容 |
| :--- | :--- |
| [详细使用说明](docs/USAGE.md) | 完整使用步骤、全部 `config.jsonc` 配置项与常见问题排查 |
| [Linux 服务端部署指南](docs/SERVER_LINUX.md) | Docker Compose / systemd 托管、Nginx WSS 反代与日常运维 |
| [大厅与 TURN 中继部署](server/deploy/README.md) | 流量与带宽评估、内置 TURN 与外部 coturn 配置 |
| [技术设计文档](docs/DESIGN.md) | 系统架构、信令协议、客户端与服务端实现细节 |

---

## License

本项目采用 [GNU Lesser General Public License v3.0 (LGPL-3.0)](LICENSE) 开源协议。
