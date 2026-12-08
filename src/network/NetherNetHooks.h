#pragma once

#include <cstdint>
#include <optional>

namespace bedlink::network {

void enableNetherNetHooks();
void disableNetherNetHooks();

// 本地世界当前联机托管使用的 NetherNet ID；未托管时为 std::nullopt。
[[nodiscard]] std::optional<uint64_t> getHostingNetworkId();

} // namespace bedlink::network
