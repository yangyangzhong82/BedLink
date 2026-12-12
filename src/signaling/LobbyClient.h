#pragma once

#include <string>
#include <nlohmann/json_fwd.hpp>

namespace bedlink::signaling {
void enableLobby();
void disableLobby();
bool connectLobby();
bool applyLobbySettings(std::string const& url, bool autoConnect);
bool validLobbyAddress(std::wstring const& address);
nlohmann::json lobbyPageState();
std::string lobbyPageAction(std::string const& action, std::string const& argument);
} // namespace bedlink::signaling
