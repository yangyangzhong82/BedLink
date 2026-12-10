#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace bedlink::network {

void enableNetherNetHooks();
void disableNetherNetHooks();

// 本地世界当前联机托管使用的 NetherNet ID；未托管时为 std::nullopt。
[[nodiscard]] std::optional<uint64_t> getHostingNetworkId();

struct WorldAnnouncement {
    std::string name, mode;
    int players, capacity;
    std::vector<uint64_t> peers;
    std::vector<std::string> playerNames;
    bool operator==(WorldAnnouncement const&) const = default;
};

[[nodiscard]] std::optional<WorldAnnouncement> getWorldAnnouncement(uint64_t hostId);

} // namespace bedlink::network
