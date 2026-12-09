#include "signaling/LobbyClient.h"

#include "Config/ConfigManager.h"
#include "ui/LobbySettings.h"
#include "mod/Entry.h"
#include "mod/Global.h"
#include "network/NetherNetHooks.h"
#include "network/SignalingRouter.h"
#include "signaling/WsClient.h"

#include "ll/api/Versions.h"
#include "ll/api/command/CommandHandle.h"
#include "ll/api/command/CommandRegistrar.h"
#include "ll/api/event/EventBus.h"
#include "ll/api/event/command/ClientCommandRegisterEvent.h"
#include "ll/api/memory/Hook.h"
#include "mc/client/game/ClientInstance.h"
#include <algorithm>
#include <atomic>
#include <map>
#include <mutex>
#include <nlohmann/json.hpp>
#include <random>
#include <stdexcept>
#include <winrt/base.h>
#include <winrt/Windows.Foundation.h>

namespace bedlink::signaling {
struct RoomArg {
    std::string room;
};

namespace {
using Json  = nlohmann::json;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

std::string frame(std::string_view type, Json payload, std::string_view request = {}) {
    Json msg{
        {"type",    type              },
        {"payload", std::move(payload)}
    };
    if (!request.empty()) msg["reqId"] = request;
    return msg.dump();
}

struct Lobby {
    network::SignalingRouter&                      router = network::SignalingRouter::getInstance();
    std::shared_ptr<WsClient>                      socket;
    std::map<std::string, Json>                    rooms;
    std::string                                    serverError;
    std::string                                    room, pending, requestedRoom;
    bool                                           host = false, ready = false, connectionLogged = false;
    uint64_t                                       localId     = 0;
    uint64_t                                       browseId    = std::uniform_int_distribution<uint64_t>(1)(random);
    int                                            protocol    = ll::getNetworkProtocolVersion();
    std::string                                    gameVersion = ll::getGameVersion().to_string();
    std::chrono::milliseconds                      base{std::clamp(config.reconnectBaseMs, 100, 30000)};
    std::chrono::milliseconds                      retry = base, heartbeat{5000};
    Clock::time_point                              nextConnect{}, nextPing{}, deadline{}, grantEnd{};
    static inline std::random_device               random;

    void clearRoom() {
        if (!room.empty()) {
            router.setOutboundSink({});
            router.clearRoutes();
        }
        room.clear();
        pending.clear();
        requestedRoom.clear();
        host = false;
    }

    void disconnect() {
        clearRoom();
        socket.reset();
        rooms.clear();
        serverError.clear();
        ready = false;
        connectionLogged = false;
    }

    void send(std::string_view type, Json payload, std::string_view request = {}) {
        if (!socket->send(frame(type, std::move(payload), request))) {
            throw std::runtime_error("WebSocket send queue unavailable");
        }
    }

    void enterRoom(std::string id, bool asHost) {
        room = std::move(id);
        host = asHost;
        pending.clear();
        requestedRoom.clear();
        router.setOutboundSink([weak  = std::weak_ptr(socket),
                                id    = room,
                                local = localId](uint64_t from, uint64_t to, std::string const& data) {
            static std::atomic<uint64_t> sequence{0};
            auto                         ws = weak.lock();
            if (!ws || from != local || data.empty() || data.size() > 65536) return false;
            return ws->send(frame(
                "signal.send",
                {
                    {"roomId",    id                        },
                    {"from",      from                      },
                    {"to",        to                        },
                    {"messageId", std::to_string(++sequence)},
                    {"data",      data                      }
            }
            ));
        });
        logger.info(tr("lobby.room", room));
    }

    void receive(Json const& message) {
        auto        type = message.at("type").get<std::string>();
        auto const& p    = message.at("payload");
        auto        req  = message.value("reqId", std::string{});
        if (type == "error") {
            auto code = p.at("code").get<std::string>();
            if (!ready) throw std::runtime_error(tr("lobby.handshake_rejected", code));
            logger.warn(tr("lobby.error", code));
            serverError = tr("lobby.error", code);
            if (req == pending) {
                pending.clear();
                requestedRoom.clear();
            }
            return;
        }
        if (!ready) {
            if (type != "welcome" || p.at("sessionId").get<std::string>().empty()) {
                throw std::runtime_error("Expected welcome");
            }
            heartbeat = std::chrono::milliseconds(std::clamp(p.at("heartbeatIntervalMs").get<int>(), 100, 60000));
            nextPing  = Clock::now() + heartbeat;
            deadline  = Clock::now() + heartbeat * 3;
            retry     = base;
            ready     = true;
            serverError.clear();
            send("room.list", Json::object(), "list");
            logger.info(tr(
                "lobby.connected_detail",
                localId,
                heartbeat.count(),
                p.value("stunServers", Json::array()).size()
            ));
            return;
        }
        if (type == "pong") {
            deadline = Clock::now() + heartbeat * 3;
        } else if (type == "room.snapshot") {
            rooms.clear();
            for (auto const& item : p.at("rooms")) {
                rooms[item.at("roomId").get<std::string>()] = item;
            }
        } else if (type == "room.delta") {
            auto id = p.at("roomId").get<std::string>();
            if (p.at("op") == "remove") {
                rooms.erase(id);
                if (id == room) clearRoom();
            } else if (p.at("op") == "upsert") {
                rooms[id] = p.at("room");
            }
        } else if (type == "room.created" && req == "create" && pending == req) {
            enterRoom(p.at("roomId").get<std::string>(), true);
        } else if (type == "room.join_approved" && req == "join" && pending == req && p.at("roomId") == requestedRoom) {
            auto peer = p.at("hostNetherNetId").get<uint64_t>();
            auto ttl  = std::chrono::seconds(std::clamp(p.at("ttlSec").get<int>(), 1, 86400));
            enterRoom(requestedRoom, false);
            grantEnd = Clock::now() + ttl;
            router.setJoinTarget(localId, peer);
        } else if (!room.empty() && p.value("roomId", std::string{}) == room) {
            if (type == "room.peer_authorized" && host) {
                auto ttl = std::chrono::seconds(std::clamp(p.at("ttlSec").get<int>(), 1, 86400));
                router.authorizeGuest(localId, p.at("guestNetherNetId").get<uint64_t>(), ttl);
            } else if (type == "room.peer_left" && host) {
                router.revokeGuest(localId, p.at("guestNetherNetId").get<uint64_t>());
            } else if (type == "signal.deliver" && p.at("to") == localId) {
                router.deliver(
                    p.at("from").get<uint64_t>(),
                    localId,
                    p.at("data").get_ref<std::string const&>(),
                    p.at("messageId").get_ref<std::string const&>()
                );
            } else if (type == "room.closed" || type == "room.left") {
                clearRoom();
            }
        }
    }

    void tick() {
        auto now       = Clock::now();
        auto hosting   = network::getHostingNetworkId();
        auto transport = hosting ? hosting : router.uniqueLocalId();
        auto id        = transport.value_or(browseId);
        if (socket && (id != localId || ((host || pending == "create") && !hosting))) {
            disconnect(); // 中心服随断线撤销旧 ID 的房间和授权。
            nextConnect = now;
        }
        if (!socket) {
            if (now < nextConnect) return;
            localId             = id;
            logger.info(tr("lobby.connect_start", config.signalingUrl, localId));
            socket              = std::make_shared<WsClient>(config.signalingUrl);
            auto const& version = Entry::getInstance().getSelf().getManifest().version;
            send(
                "hello",
                {
                    {"clientNetherNetId", id},
                    {"playerName", fmt::format("BedLink-{:04X}", browseId & 0xffff)},
                    {"mcVersion", gameVersion},
                    {"modVersion", version ? version->to_string() : ""},
                    {"protocolVersion", protocol}
            },
                "hello"
            );
            logger.info(tr("lobby.hello_queued", gameVersion, version ? version->to_string() : "", protocol));
            deadline = now + 15s;
        }
        std::deque<std::string> incoming;
        if (!socket->poll(incoming)) throw std::runtime_error("WebSocket closed by remote server");
        if (socket->connected() && !connectionLogged) {
            connectionLogged = true;
            logger.info(tr("lobby.websocket_open"));
        }
        for (auto const& msg : incoming) receive(Json::parse(msg));
        if (now >= deadline) throw std::runtime_error("Lobby handshake or heartbeat timed out");
        if (ready && now >= nextPing) {
            auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                          std::chrono::system_clock::now().time_since_epoch()
            )
                          .count();
            send(
                "ping",
                {
                    {"clientTs", ms}
            }
            );
            nextPing = now + heartbeat;
        }
        if (!room.empty() && !host && grantEnd != Clock::time_point{} && now >= grantEnd) {
            router.clearJoinTarget();
            grantEnd = {};
        }
    }

    void failed(std::string const& reason) {
        disconnect();
        serverError = reason;
        logger.warn(tr("lobby.retry", config.signalingUrl, reason, retry.count()));
        nextConnect = Clock::now() + retry;
        retry       = std::min(retry * 2, std::chrono::milliseconds(30000));
    }
};

// 主循环和命令串行访问会话，NetherNet 出站只访问 WebSocket 自身的队列。
std::mutex             mutex;
std::shared_ptr<Lobby> lobby;
Clock::time_point      nextTick{};
ll::event::ListenerPtr commandListener;
bool                   commandsRegistered = false;

void tickLobby() {
    auto now = Clock::now();
    if (now < nextTick) return;
    nextTick = now + 50ms;

    std::lock_guard lock(mutex);
    if (!lobby) return;
    try {
        lobby->tick();
    } catch (winrt::hresult_error const& error) {
        lobby->failed(fmt::format("{} (0x{:08X})", winrt::to_string(error.message()),
                                  static_cast<uint32_t>(error.code().value)));
    } catch (std::exception const& error) {
        lobby->failed(error.what());
    }
}

LL_TYPE_INSTANCE_HOOK(
    LobbyUpdateHook,
    ll::memory::HookPriority::Normal,
    ClientInstance,
    &ClientInstance::$update,
    bool,
    bool isInitFinished,
    bool allowGameUpdate
) {
    bool updated = origin(isInitFinished, allowGameUpdate);
    tickLobby();
    return updated;
}

using LobbyUpdateHookRegistrar = ll::memory::HookRegistrar<LobbyUpdateHook>;

std::string_view requestRoom(std::string_view command, std::string const& arg) {
    std::lock_guard lock(mutex);
    if (!lobby || !lobby->ready) {
        return "lobby.offline";
    }
    auto& s = *lobby;
    bool hasRoom = !s.room.empty();
    if (!s.pending.empty() || (command == "leave" && !hasRoom) || (command != "leave" && hasRoom)) {
        return "lobby.room_state";
    }
    auto hosting   = network::getHostingNetworkId();
    auto transport = hosting ? hosting : s.router.uniqueLocalId();
    if (command != "leave" && (transport != s.localId || (command == "create" && !hosting))) {
        return "lobby.need_transport";
    }
    if (command == "create") {
        s.send(
            "room.create",
            {
                {"hostNetherNetId", s.localId               },
                {"roomName",        arg                     },
                {"worldName",       arg                     },
                {"region",          config.defaultRegion    },
                {"maxPlayers",      config.defaultMaxPlayers}
        },
            command
        );
    } else if (command == "join") {
        s.send(
            "room.join_request",
            {
                {"roomId",           arg       },
                {"guestNetherNetId", s.localId },
                {"protocolVersion",  s.protocol}
        },
            command
        );
        s.requestedRoom = arg;
    } else {
        s.send(
            s.host ? "room.close" : "room.leave",
            {
                {"roomId", s.room}
        },
            command
        );
    }
    s.pending = command;
    s.serverError.clear();
    return {};
}

void roomCommand(CommandOutput& out, std::string_view command, std::string const& arg = {}) {
    if (command == "list") {
        std::lock_guard lock(mutex);
        if (!lobby || !lobby->ready) { out.error(tr("lobby.offline")); return; }
        out.success(tr("lobby.count", lobby->rooms.size()));
        for (auto const& [id, room] : lobby->rooms) out.success("{}  {}", id, room.at("roomName").get<std::string>());
        return;
    }
    auto error = requestRoom(command, arg);
    if (error.empty()) out.success(tr("lobby.requested"));
    else out.error(tr(error));
}

void registerCommands() {
    auto& cmd = ll::command::CommandRegistrar::getClientInstance().getOrCreateCommand(
        "bedlink",
        std::string(tr("lobby.command"))
    );
    cmd.overload().text("settings").execute([] { ui::openLobbySettings(); });
    cmd.overload().text("connect").execute([](CommandOrigin const&, CommandOutput& out) {
        std::lock_guard lock(mutex);
        if (!lobby) {
            lobby = std::make_shared<Lobby>();
        }
        out.success(tr(lobby->ready ? "lobby.online" : "lobby.connecting"));
    });
    cmd.overload().text("list").execute([](CommandOrigin const&, CommandOutput& out) { roomCommand(out, "list"); });
    cmd.overload().text("leave").execute([](CommandOrigin const&, CommandOutput& out) { roomCommand(out, "leave"); });
    cmd.overload<RoomArg>().text("create").required("room").execute(
        [](CommandOrigin const&, CommandOutput& out, RoomArg const& arg) { roomCommand(out, "create", arg.room); }
    );
    cmd.overload<RoomArg>().text("join").required("room").execute(
        [](CommandOrigin const&, CommandOutput& out, RoomArg const& arg) { roomCommand(out, "join", arg.room); }
    );
}
} // namespace

nlohmann::json lobbyPageState() {
    std::lock_guard lock(mutex);
    auto rooms = Json::array();
    if (lobby) for (auto const& [_, room] : lobby->rooms) rooms.push_back(room);
    std::string status = lobby ? (lobby->ready ? "online" : "connecting") : "offline";
    std::string retryMessage;
    if (lobby && !lobby->socket && !lobby->serverError.empty()) {
        auto seconds = std::chrono::ceil<std::chrono::seconds>(lobby->nextConnect - Clock::now()).count();
        if (seconds > 0) {
            retryMessage = tr("page.retry_in", seconds);
            status = "retrying";
        }
    }
    return {{"rooms", std::move(rooms)}, {"room", lobby ? lobby->room : ""}, {"pending", lobby && !lobby->pending.empty()},
            {"host", lobby && lobby->host}, {"hosting", network::getHostingNetworkId().has_value()},
            {"error", lobby ? lobby->serverError : ""}, {"status", status}, {"retryMessage", retryMessage},
            {"address", config.signalingUrl}, {"autoConnect", config.autoConnect}};
}

std::string lobbyPageAction(std::string const& action, std::string const& argument) {
    if (action != "join" && action != "leave" && action != "create")
        return std::string(tr("lobby.room_state"));
    if (action == "create" && argument.empty()) return std::string(tr("lobby.room_name_required"));
    auto error = requestRoom(action, argument);
    return error.empty() ? std::string{} : std::string(tr(error));
}

bool validLobbyAddress(std::wstring const& address) {
    if ((_wcsnicmp(address.c_str(), L"ws://", 5) && _wcsnicmp(address.c_str(), L"wss://", 6))
        || address.find_first_of(L" \t\r\n#") != std::wstring::npos)
        return false;
    try {
        winrt::Windows::Foundation::Uri uri(address);
        return (uri.SchemeName() == L"ws" || uri.SchemeName() == L"wss") && !uri.Host().empty();
    } catch (winrt::hresult_error const&) {
        return false;
    }
}

bool applyLobbySettings(std::string const& url, bool autoConnect) {
    std::lock_guard lock(mutex);
    bool addressChanged = url != config.signalingUrl;
    if (addressChanged || autoConnect != config.autoConnect) {
        if (!ConfigManager::getInstance().saveLobbySettings(url, autoConnect)) return false;
    }
    if (!lobby) {
        lobby = std::make_shared<Lobby>();
    } else if (addressChanged || !lobby->ready) {
        lobby->disconnect();
        lobby->retry = lobby->base;
        lobby->nextConnect = {};
    }
    return true;
}

void enableLobby() {
    LobbyUpdateHookRegistrar::hook();
    commandListener = ll::event::EventBus::getInstance().emplaceListener<ll::event::ClientCommandRegisterEvent>(
        [](ll::event::ClientCommandRegisterEvent&) {
            if (commandsRegistered) return;
            registerCommands();
            commandsRegistered = true;
            logger.info(tr("lobby.commands_registered"));
        }
    );
    std::lock_guard lock(mutex);
    if (config.autoConnect && !lobby) {
        logger.info(tr("lobby.auto_connect", config.signalingUrl));
        lobby = std::make_shared<Lobby>();
    } else if (!config.autoConnect) {
        logger.info(tr("lobby.auto_connect_disabled"));
    }
}

void disableLobby() {
    LobbyUpdateHookRegistrar::unhook();
    if (commandListener) {
        ll::event::EventBus::getInstance().removeListener(commandListener);
        commandListener.reset();
    }
    commandsRegistered = false;
    std::lock_guard lock(mutex);
    if (!lobby) return;
    lobby->disconnect();
    lobby.reset();
}

} // namespace bedlink::signaling
