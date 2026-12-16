#pragma once

#include "Reflectable.h"
#include "ll/api/io/LogLevel.h"
#include <string>
#include <string_view>
#include <vector>

namespace bedlink {

inline constexpr std::string_view kDefaultSignalingUrl = "ws://Z9C.52MC.PRO:32030/ws";

struct Config {
    int              version                  = 1;
    ll::io::LogLevel logLevel                 = ll::io::LogLevel::Info;
    std::string      language                 = "zh_CN";

    // 中心信令服务器 WebSocket 地址（ws:// 或 wss://），留空时自动回填并使用默认地址
    std::string      signalingUrl             = std::string(kDefaultSignalingUrl);
    // 大厅显示名，留空使用游戏内玩家名
    std::string      displayName              = "";
    // 游戏启动后自动连接已配置的中心服
    bool             autoConnect              = true;
    // 断线重连基础间隔（毫秒），指数退避上限 30s
    int              reconnectBaseMs          = 2000;
    std::string      connectionStrategy       = "auto";
    // 大厅界面开关热键（Windows VK 码，0x77 = F8）
    int              toggleHotkeyVk           = 0x77;
    // 房主默认最大人数与区域标签
    int              defaultMaxPlayers        = 8;
    std::string      defaultRegion            = "CN";
    // 中心服未下发 STUN 时使用的本地兜底列表
    std::vector<std::string> fallbackStunServers = {
        "stun:stun.miwifi.com:3478",
        "stun:stun.cloudflare.com:3478",
    };
};

template <>
struct is_reflectable<Config> : std::true_type {};

} // namespace bedlink
