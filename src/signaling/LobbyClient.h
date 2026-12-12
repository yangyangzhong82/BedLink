#pragma once

#include <string>
#include <string_view>
#include <nlohmann/json_fwd.hpp>

namespace bedlink::signaling {
void enableLobby();
void disableLobby();
std::string_view connectLobby();
bool applyLobbySettings(std::string const& url, bool autoConnect);
bool validLobbyAddress(std::wstring const& address);
nlohmann::json lobbyPageState();
std::string lobbyPageAction(std::string const& action, std::string const& argument);
} // namespace bedlink::signaling
