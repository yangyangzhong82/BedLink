#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <nlohmann/json_fwd.hpp>

namespace bedlink::signaling {
void enableLobby();
void disableLobby();
void notifyGuestConnectFailed(uint64_t hostId);
std::string_view connectLobby();
std::string resolveLobbyAddress(std::string_view address);
bool applyLobbySettings(std::string const& url, bool autoConnect, std::string const& strategy = {});
bool validLobbyAddress(std::wstring const& address);
nlohmann::json lobbyPageState();
std::string lobbyPageAction(std::string const& action, std::string const& argument);
} // namespace bedlink::signaling
