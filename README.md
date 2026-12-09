# BedLink

Minecraft Bedrock 客户端多人联机大厅模组（LeviLamina Client）。无需添加 Xbox 好友、无需端口映射，即可发布本地存档为房间或一键加入他人房间。

设计文档见 [docs/DESIGN.md](docs/DESIGN.md)。

## 构建

```powershell
xmake f -a x64 -m release -p windows --toolchain=clang-cl --target_type=client -y
xmake -y
```

产物输出到 `bin/BedLink/`。

## 启动大厅服务端

部署时，直接启动 `bedlink-server`（Windows 为 `bedlink-server.exe`）。首次启动会在程序旁生成 `bedlink-server.json` 并启动大厅。以后编辑这个文件并重启服务即可，示例默认值如下。

```json
{
    "listen": "127.0.0.1:8080",
    "stunServers": ["stun:stun.cloudflare.com:3478"]
}
```

- **同机反向代理**可直接使用默认配置，将 `wss://你的域名/ws` 转发到 `ws://127.0.0.1:8080/ws`。
- **客户端直接连接**时，把 `listen` 改为 `0.0.0.0:8080`，允许该 TCP 端口入站，玩家填写 `ws://服务器IP:8080/ws`。
- **自定义配置位置**可用 `-config 配置文件路径`。原有 `-listen` 和 `-stun` 仍可覆盖本次启动的设置。

从源码运行需 Go 1.24 或更高版本。在仓库根目录执行以下命令，配置文件会保存在 `server` 目录中。

```powershell
cd server
go run ./cmd/bedlink-server -config bedlink-server.json
```

基础版支持无密码房间。房间人数按房主及已获准且仍在房间内的大厅连接计算。信令授权有效期为 10 分钟。客机离开或断线时释放名额，房主离开时关闭房间。

在仓库根目录运行 `.\scripts\check-lobby.ps1` 即可自检。脚本用当前 Go 源码在随机本地端口启动临时大厅，模拟房主和客机完成建房、查房、入房、双向信令及断线清理。运行结束自动关闭大厅，失败时会打印具体步骤并返回非零退出码。

## 客户端连接大厅

安装整个 `bin/BedLink/` 模组目录并启动游戏。在 **游戏 → 世界** 页点击与“创建新世界”同一行的 **联机大厅**，即可查看房间、房主和人数，选择房间可以申请加入。此入口适配 Windows 基岩版 1.26.60.05 的 OreUI 菜单。

在大厅内点 **大厅设置**，输入中心服的完整地址，例如 `wss://lobby.example.org/ws` 或 `ws://192.168.1.10:8080/ws`，选择是否在下次启动时自动连接，再点 **保存并连接**。保存后返回房间列表，页面会显示连接状态。切换中心服会退出原大厅房间。F8 和 `/bedlink settings` 也可以打开快捷设置。

| 客户端命令 | 用途 |
| --- | --- |
| `/bedlink list` | 显示已同步的房间名和房间 ID |
| `/bedlink create 房间名` | 将当前多人世界发布到大厅，使用配置中的人数上限和区域 |
| `/bedlink join 房间ID` | 从主菜单申请加入房间，获批后由游戏连接房主的世界 |
| `/bedlink leave` | 客机退出大厅房间，房主执行时关闭房间 |

主菜单可用临时 ID 浏览和申请入房。游戏开始连接时，如果客机的 NetherNet ID 发生变化，中心服会在同一连接上更新授权并保留房间名额，此功能需要同步更新大厅服务端。大厅用临时昵称显示客户端，发布时使用输入的房间名作为世界标签。连接中断后会清除房间和授权，按 `reconnectBaseMs` 指数退避重连，最长间隔 30 秒。

## License

CC0-1.0 © LeviMC (LiteLDev)
