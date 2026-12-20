#include "signaling/LobbyClient.h"
#include "signaling/ConnectionStrategy.h"

#include "Config/ConfigManager.h"
#include "ui/LobbyCommandForm.h"
#include "ui/LobbyPage.h"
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
#include "ll/api/event/client/ClientCancelJoinLevelEvent.h"
#include "ll/api/event/client/ClientExitLevelEvent.h"
#include "ll/api/event/client/ClientJoinLevelEvent.h"
#include "ll/api/event/client/ClientStartJoinLevelEvent.h"
#include "ll/api/event/command/ClientCommandRegisterEvent.h"
#include "mod/HookDiagnostics.h"
#include "ll/api/service/TargetedBedrock.h"
#include "mc/client/events/PlayerJoinWorldContext.h"
#include "mc/client/game/ClientInstance.h"
#include "mc/client/gui/screens/interfaces/ISceneStack.h"
#include "mc/client/network/ClientNetworkHandler.h"
#include "mc/client/player/LocalPlayer.h"
#include "mc/network/GameConnectionInfo.h"
#include "mc/network/GamePublishSetting.h"
#include "mc/network/TransportLayer.h"
#include "mc/world/actor/player/PlayerListEntry.h"
#include "mc/world/level/Level.h"
#include "mc/world/level/storage/LevelData.h"
#include <algorithm>
#include <atomic>
#include <magic_enum/magic_enum.hpp>
#include <map>
#include <mutex>
#include <nlohmann/json.hpp>
#include <random>
#include <stdexcept>
#include <utility>
#include <vector>
#include <Windows.h>
#include <winrt/base.h>
#include <winrt/Windows.Foundation.h>

// 客户端内联了默认构造，TypedStorage 会构造空的 partyId 和遥测 optional。
PlayerJoinWorldContext::PlayerJoinWorldContext()
: isPartyLeader(false), isPartyDestination(false), isServerTransfer(false),
  reconnectionType(Connection::ReconnectionType::None) {}

namespace bedlink::signaling {
struct RoomArg {
    std::string room;
};

namespace {
using Json  = nlohmann::json;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

// 由大厅互斥锁保护，只保留可展示给玩家的本地化键。
std::string_view lastErrorKey;

std::atomic_bool guestJoined{false};
std::atomic_bool guestExited{false};
std::atomic_bool guestFailed{false};
std::atomic<ClientInstance*> guestClient{nullptr};

// 广播更新是异步的，收到客机申请时再读取 Xbox 管理器当前的加入策略。
std::string_view xboxLobbyJoinability() {
    enum class Joinability : uint32_t { None, JoinableByFriends, InviteOnly, DisableWhileGameInProgress, Closed };
    using GetJoinability = Joinability(WINAPI*)();
    auto module = GetModuleHandleW(L"Microsoft.Xbox.Services.C.Thunks.dll");
    if (!module) return "Unavailable";
    auto read = reinterpret_cast<GetJoinability>(GetProcAddress(module, "XblMultiplayerManagerJoinability"));
    if (!read) return "Unavailable";
    auto name = magic_enum::enum_name(read());
    return name.empty() ? "Unknown" : name;
}

// 只展示 Xbox 当前发布的广播范围，不记录会话内容。
std::string_view xboxBroadcastSetting() {
    using ReadProperties = char const*(WINAPI*)();
    auto module = GetModuleHandleW(L"Microsoft.Xbox.Services.C.Thunks.dll");
    if (!module) return "Unavailable";
    auto read = reinterpret_cast<ReadProperties>(GetProcAddress(module, "XblMultiplayerManagerLobbySessionPropertiesJson"));
    auto json = read ? read() : nullptr;
    if (!json) return "Unavailable";
    auto properties = Json::parse(json, nullptr, false);
    auto setting = properties.find("BroadcastSetting");
    if (setting == properties.end() || !setting->is_number_integer()) return "Unknown";
    auto name = magic_enum::enum_name(static_cast<Social::GamePublishSetting>(setting->get<int>()));
    return name.empty() ? "Unknown" : name;
}

std::string lobbyPlayerName() {
    if (config.displayName.size() <= 256 && config.displayName.find_first_not_of(" \t\r\n") != std::string::npos) {
        return config.displayName;
    }
    if (auto client = ll::service::getClientInstance()) {
        if (auto* player = client->getLocalPlayer(); player && !player->mName.get().empty()) {
            return player->mName.get();
        }
    }
    return std::string(tr("lobby.unnamed_player"));
}

struct WorldJoin {
    uint64_t hostId;
    std::string roomName, worldName;
    std::shared_ptr<bool> cancelled;

    void start(ClientInstance& client) const {
        NetherNet::NetworkID address;
        address.emplace<NetherNet::P2P::NetworkID>(NetherNet::P2P::NetworkID{hostId});
        // 大厅回注的是远程信令。LAN 分支不生成客机身份断言，普通 WebRTC 又不会自动选中 NetherNet。
        Social::GameConnectionInfo connection(Social::ConnectionType::WebSocketsWebRTCSignaling, address);
        connection.mTransportType = TransportLayer::NetherWebSockets;
        // 让原版外服进度页负责启动连接和处理取消，避免在场景之外再发起一次连接。
        client.startExternalNetworkWorld(std::move(connection), roomName, PlayerJoinWorldContext{});
    }
};

std::string frame(std::string_view type, Json payload, std::string_view request = {}) {
    Json msg{
        {"type",    type              },
        {"payload", std::move(payload)}
    };
    if (!request.empty()) msg["reqId"] = request;
    return msg.dump();
}

void logIceCandidates(
    std::string_view direction,
    uint64_t local,
    uint64_t peer,
    std::string_view signal,
    bool directOnly,
    bool relayOnly
) {
    size_t host = 0, srflx = 0, relay = 0, other = 0, total = 0;
    size_t pos = 0;
    while ((pos = signal.find("candidate:", pos)) != std::string_view::npos) {
        auto end = signal.find_first_of("\r\n", pos);
        auto candidate = signal.substr(pos, end == std::string_view::npos ? signal.size() - pos : end - pos);
        auto typePos = candidate.find(" typ ");
        auto type = typePos == std::string_view::npos
                        ? std::string_view{}
                        : candidate.substr(typePos + 5, candidate.find_first_of(" \t", typePos + 5) - (typePos + 5));
        if (type == "host") ++host;
        else if (type == "srflx") ++srflx;
        else if (type == "relay") ++relay;
        else ++other;

        auto action = directOnly && type == "relay" ? "filtered_directOnly"
                    : relayOnly && type != "relay" ? "filtered_relayOnly"
                                                    : "allowed_by_policy";
        diag::event(
            "ice_candidate direction={} local={} peer={} action={} candidate={}",
            direction,
            local,
            peer,
            action,
            std::string(candidate)
        );
        ++total;
        pos = end == std::string_view::npos ? signal.size() : end + 1;
    }
    if (total) {
        auto end = signal.find(' ');
        auto kind = signal.substr(0, end);
        diag::event(
            "ice_candidate_summary direction={} local={} peer={} signal={} total={} host={} srflx={} relay={} other={}",
            direction,
            local,
            peer,
            kind,
            total,
            host,
            srflx,
            relay,
            other
        );
    }
}

std::string_view lobbyErrorKey(std::string_view code, std::string_view detail, std::string_view request, bool host) {
    if (code == "ROOM_FULL") return "lobby.room_full";
    if (code == "TURN_REQUIRED") return "lobby.turn_required";
    if (code == "PEER_OFFLINE" || (code == "ROOM_NOT_FOUND" && detail == "Host disconnected")) {
        return host ? "lobby.guest_offline" : "lobby.host_offline";
    }
    if (code == "ROOM_NOT_FOUND") return "lobby.room_not_found";
    if (code == "SIGNAL_UNAUTHORIZED" && detail == "Room signaling grant expired") return "lobby.grant_expired";
    if (code == "UNKNOWN_TYPE") return "lobby.unsupported_feature";
    if (code == "INVALID_REQUEST" && (request == "create" || request.starts_with("update-"))) {
        return "lobby.world_rejected";
    }
    if (code == "PROTOCOL_MISMATCH") return "lobby.protocol_mismatch";
    if (code == "ALREADY_IN_ROOM") return "lobby.already_in_room";
    if (code == "HOST_ALREADY_ACTIVE") return "lobby.host_already_active";
    if (code == "ID_IN_USE") return "lobby.id_in_use";
    return "lobby.request_failed";
}

struct LobbyError : std::runtime_error {
    LobbyError(std::string_view key, std::string const& detail) : std::runtime_error(detail), key(key) {}

    std::string_view key;
};

std::optional<network::WorldAnnouncement> worldForRoomCreation(uint64_t hostId);

struct Publication {
    uint64_t session;
    std::string name, lastRoom;
};

struct Lobby {
    network::SignalingRouter&                      router = network::SignalingRouter::getInstance();
    std::map<uint64_t, CandidateWindow>            candidateWindows;
    ConnectionStrategy                            strategy = ConnectionStrategy::Auto;
    bool                                          detachedGuest = false;
    uint64_t                                      detachedHostSession = 0;
    std::shared_ptr<WsClient>                      socket;
    std::map<std::string, Json>                    rooms;
    std::vector<std::string>                       stunServers;
    std::string                                    serverError;
    std::string_view                               syncError;
    bool                                           hasTurnConfig = false;
    std::string                                    room, pending, requestedRoom;
    bool                                           hasLocalPlayer = false;
    std::optional<WorldJoin>                       worldJoin;
    std::shared_ptr<bool>                          joinCancelled;
    bool                                           joinSubmitted = false;
    std::string                                    lastJoinScreen;
    bool                                           host = false, ready = false, connectionLogged = false;
    std::optional<Publication>                    publication;
    std::string                                    publishNotice;
    bool                                           worldUpdates = false, updateAck = false;
    std::optional<network::WorldAnnouncement>      advertised, inFlight;
    uint64_t                                       updateSequence = 0;
    std::string                                    updateRequest;
    Clock::time_point                              updateDeadline{}, retryUpdate{}, refreshUpdate{};
    uint64_t                                       localId     = 0;
    uint64_t                                       browseId    = std::uniform_int_distribution<uint64_t>(1)(random);
    int                                            protocol    = ll::getNetworkProtocolVersion();
    Json                                           lobbyRttMs  = nullptr;
    std::string                                    gameVersion = ll::getGameVersion().to_string();
    std::chrono::milliseconds                      base{std::clamp(config.reconnectBaseMs, 100, 30000)};
    std::chrono::milliseconds                      retry = base, heartbeat{5000};
    Clock::time_point                              nextConnect{}, nextPing{}, deadline{}, grantEnd{};
    Clock::time_point                              requestDeadline{};
    static inline std::random_device               random;

    void setPublished(bool published) {
        router.setPublishedSession(published ? publication->session : 0);
        network::setPublicBroadcast(publication->session, published);
    }

    void clearRoom(bool keepGame = false) {
        if (host && publication) setPublished(false);
        candidateWindows.clear();
        if (keepGame && !host && joinCancelled && guestJoined && !guestExited) detachedGuest = true;
        if (!detachedGuest) guestClient = nullptr;
        grantEnd = {};
        joinSubmitted = false;
        lastJoinScreen.clear();
        worldJoin.reset();
        if (joinCancelled) {
            *joinCancelled = true;
            joinCancelled.reset();
        }
        if (!room.empty()) {
            diag::event("room_leave role={} local={}", host ? "host" : "guest", localId);
            if (!host) diag::guestAttempt = 0;
            router.setOutboundSink({});
            router.clearRoutes(detachedGuest || detachedHostSession != 0);
        }
        room.clear();
        pending.clear();
        requestedRoom.clear();
        host = false;
        publication.reset();
        publishNotice.clear();
        advertised.reset();
        inFlight.reset();
        updateRequest.clear();
        retryUpdate = {};
        syncError = {};
        hasTurnConfig = false;
    }

    void finishDetachedGame() {
        if (detachedGuest) {
            detachedGuest = false;
            guestClient = nullptr;
        }
        detachedHostSession = 0;
        router.clearRoutes();
    }

    void disconnect(bool keepGame = false) {
        if (!keepGame && (detachedGuest || detachedHostSession)) finishDetachedGame();
        clearRoom(keepGame);
        socket.reset();
        rooms.clear();
        stunServers.clear();
        serverError.clear();
        ready = false;
        lobbyRttMs = nullptr;
        connectionLogged = false;
    }

    void setError(std::string_view key) {
        lastErrorKey = key;
        serverError = tr(key);
    }

    void send(std::string_view type, Json payload, std::string_view request = {}) {
        if (!socket->send(frame(type, std::move(payload), request))) {
            lastErrorKey = "lobby.send_queue_unavailable";
            throw LobbyError(lastErrorKey, "WebSocket send queue unavailable");
        }
    }

    void publishWorld(std::string const& name, network::WorldAnnouncement world) {
        strategy = parseStrategy(config.connectionStrategy);
        send("room.create", {{"hostNetherNetId", localId}, {"roomName", name},
                             {"relayOnly", strategy == ConnectionStrategy::RelayOnly},
                             {"hostName", lobbyPlayerName()}, {"worldName", world.name}, {"gameMode", world.mode},
                             {"currentPlayers", world.players}, {"playerNames", world.playerNames},
                             {"region", config.defaultRegion}, {"maxPlayers", world.capacity}}, "create");
        inFlight = std::move(world);
        awaitReply("create");
        serverError.clear();
    }

    void retryWorldUpdate(std::string_view key) {
        lastErrorKey = syncError = key;
        inFlight.reset();
        advertised.reset();
        updateRequest.clear();
        retryUpdate = Clock::now() + 5s;
    }

    void syncWorld(Clock::time_point now) {
        if (inFlight) {
            if (now >= updateDeadline) retryWorldUpdate("lobby.sync_retry");
            return;
        }
        if (now < retryUpdate) return;
        auto current = network::getWorldAnnouncement(localId);
        if (!current || (current == advertised && (updateAck || now < refreshUpdate))) return;
        updateRequest = "update-" + std::to_string(++updateSequence);
        send("room.update", {{"roomId", room}, {"worldName", current->name}, {"gameMode", current->mode},
                             {"currentPlayers", current->players}, {"maxPlayers", current->capacity},
                             {"connectedPeers", current->peers}, {"playerNames", current->playerNames}}, updateRequest);
        if (updateAck) {
            inFlight = std::move(current);
            updateDeadline = now + 10s;
        } else {
            // 旧中心服不回执，定期重发完整状态以修正可能的偏差。
            advertised = std::move(current);
            refreshUpdate = now + 60s;
            retryUpdate = {};
        }
    }

    std::vector<NetherNet::StunRelayServer> relayServers(Json const& payload) {
        std::vector<NetherNet::StunRelayServer> servers;
        auto ice = payload.find("iceServers");
        if (ice != payload.end() && !ice->is_null()) {
            for (auto const& server : *ice) {
                auto const& urls = server.at("urls");
                auto username = server.value("username", std::string{});
                auto password = server.value("credential", std::string{});
                auto append = [&](std::string const& uri) {
                    if (!uri.empty()) servers.push_back({uri, username, password});
                };
                if (urls.is_string()) append(urls.get_ref<std::string const&>());
                else for (auto const& url : urls) append(url.get_ref<std::string const&>());
            }
        }
        hasTurnConfig = std::ranges::any_of(servers, [](auto const& server) {
            auto const* uri = server.mUri.c_str();
            return _strnicmp(uri, "turn:", 5) == 0 || _strnicmp(uri, "turns:", 6) == 0;
        });
        // 仅下发 TURN 时也需要 STUN 来探测公网直连地址。
        if (std::ranges::none_of(servers, [](auto const& server) {
                auto const* uri = server.mUri.c_str();
                return _strnicmp(uri, "stun:", 5) == 0 || _strnicmp(uri, "stuns:", 6) == 0;
            })) {
            auto append = [&](std::string const& uri) {
                if (!uri.empty() && !std::ranges::any_of(servers, [&](auto const& s) { return s.mUri == uri; })) {
                    servers.push_back({uri, {}, {}});
                }
            };
            for (auto const& uri : stunServers) append(uri);
            for (auto const& uri : config.fallbackStunServers) append(uri);
        }
        return servers;
    }

    void enterRoom(std::string id, bool asHost) {
        room = std::move(id);
        host = asHost;
        pending.clear();
        requestedRoom.clear();
        router.setOutboundSink([weak = std::weak_ptr(socket), id = room, relayOnly = strategy == ConnectionStrategy::RelayOnly,
                                directOnly = strategy == ConnectionStrategy::DirectOnly, asHost, local = localId](uint64_t from, uint64_t to, std::string const& data) {
            static std::atomic<uint64_t> sequence{0};
            auto                         ws = weak.lock();
            if (!ws || (asHost && from != local) || data.empty() || data.size() > 65536) return false;
            std::string signal = data;
            logIceCandidates("out", from, to, signal, directOnly, relayOnly);
            bool const containsRelay = signal.find(" typ relay") != std::string::npos;
            if (directOnly && !keepDirectCandidates(signal)) {
                diag::event("ice_candidate_filtered direction=out local={} peer={} type=relay policy=directOnly", from, to);
                return true;
            }
            if (directOnly && containsRelay) {
                diag::event("ice_candidate_filtered direction=out local={} peer={} type=relay policy=directOnly", from, to);
            }
            if (relayOnly && !keepRelayCandidates(signal)) return true;
            return ws->send(frame(
                "signal.send",
                {
                    {"roomId",    id                        },
                    {"from",      from                      },
                    {"to",        to                        },
                    {"messageId", std::to_string(++sequence)},
                    {"data",      std::move(signal)         }
            }
            ));
        });
        diag::event("room_enter role={} local={}", asHost ? "host" : "guest", localId);
        diag::event("ice_policy strategy={} has_turn={}", static_cast<int>(strategy), hasTurnConfig);
        logger.info(tr("lobby.room", room));
    }

    void releaseCandidates(uint64_t peer) {
        auto window = candidateWindows.extract(peer);
        if (window.empty()) return;
        for (auto const& candidate : window.mapped().deferred) {
            router.deliver(peer, localId, candidate.data, candidate.messageId);
        }
    }

    void receiveSignal(uint64_t peer, std::string data, std::string const& messageId) {
        logIceCandidates("in", localId, peer, data,
                         strategy == ConnectionStrategy::DirectOnly,
                         strategy == ConnectionStrategy::RelayOnly);
        if (strategy == ConnectionStrategy::DirectOnly) {
            bool const containsRelay = data.find(" typ relay") != std::string::npos;
            if (!keepDirectCandidates(data)) {
                diag::event("ice_candidate_filtered direction=in local={} peer={} type=relay policy=directOnly", localId, peer);
                return;
            }
            if (containsRelay) {
                diag::event("ice_candidate_filtered direction=in local={} peer={} type=relay policy=directOnly", localId, peer);
            }
        }
        if (strategy == ConnectionStrategy::RelayOnly && !keepRelayCandidates(data)) return;
        if (data.starts_with("CONNECTREQUEST ") || data.starts_with("CONNECTRESPONSE ")) {
            candidateWindows.erase(peer);
            if (!router.deliver(peer, localId, data, messageId)) {
                if (!host && !guestJoined) guestFailed = true;
            } else if (strategy != ConnectionStrategy::RelayOnly) {
                bool preferRelay = strategy == ConnectionStrategy::PreferRelay && hasTurnConfig;
                auto delay = strategy == ConnectionStrategy::PreferDirect ? 1500ms : 500ms;
                candidateWindows.emplace(peer, CandidateWindow{Clock::now() + delay, !preferRelay, {}});
            }
            return;
        }
        if (data.starts_with("CONNECTERROR ")) {
            candidateWindows.erase(peer);
            if (!host && !guestJoined) guestFailed = true;
        }
        if (data.starts_with("CANDIDATEADD ")) {
            auto it = candidateWindows.find(peer);
            if (it != candidateWindows.end() && relayCandidate(data) == it->second.delayRelay) {
                auto& window = it->second;
                if (Clock::now() < window.until && window.deferred.size() < 16 && data.size() <= 2048
                    && messageId.size() <= 128) {
                    window.deferred.push_back({std::move(data), messageId});
                    return;
                }
                releaseCandidates(peer);
            }
        }
        router.deliver(peer, localId, data, messageId);
    }

    void receive(Json const& message) {
        auto        type = message.at("type").get<std::string>();
        auto const& p    = message.at("payload");
        auto        req  = message.value("reqId", std::string{});
        if (type == "error") {
            auto code = p.at("code").get<std::string>();
            // 现有中心服对部分原因共用错误码，细分时只匹配其固定文本。
            auto detail = p.find("message");
            auto key = lobbyErrorKey(code, detail != p.end() && detail->is_string()
                                               ? std::string_view(detail->get_ref<std::string const&>())
                                               : std::string_view{}, req, host);
            if (!ready) throw LobbyError(key, tr("lobby.handshake_rejected", code));
            logger.warn(tr("lobby.error", code));
            if (req.starts_with("update-")) {
                if (req == updateRequest) retryWorldUpdate(key);
                return;
            }
            if (pending == "leave" && req == "join") return;
            if (req == "leave" && pending == req && !host) {
                if (code != "ROOM_NOT_FOUND") throw LobbyError(key, code);
                clearRoom();
                return;
            }
            if (joinCancelled && !guestJoined && (req == "bind_guest" || code == "SIGNAL_UNAUTHORIZED" || code == "PEER_OFFLINE")) {
                setError(key);
                *joinCancelled = true;
            } else if (!joinCancelled || !*joinCancelled) {
                setError(key);
            }
            if (req == pending) {
                if (req == "create") {
                    publication.reset();
                    inFlight.reset();
                }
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
            auto stun = p.find("stunServers");
            stunServers = stun != p.end() && !stun->is_null() ? stun->get<std::vector<std::string>>()
                                                            : std::vector<std::string>{};
            worldUpdates = p.value("worldUpdates", false);
            updateAck = p.value("worldUpdateAck", false);
            retry     = base;
            ready     = true;
            serverError.clear();
            send("room.list", {{"chunked", true}}, "list");
            logger.info(tr(
                "lobby.connected_detail",
                localId,
                heartbeat.count(),
                stunServers.size()
            ));
            return;
        }
        if (type == "pong") {
            deadline = Clock::now() + heartbeat * 3;
            lobbyRttMs = p.value("lobbyRttMs", Json(nullptr));
        } else if (type == "room.snapshot") {
            decltype(rooms) snapshot;
            for (auto const& item : p.at("rooms").get_ref<Json::array_t const&>()) {
                item.at("roomName").get_ref<std::string const&>();
                snapshot[item.at("roomId").get<std::string>()] = item;
            }
            if (p.value("append", false)) {
                rooms.merge(snapshot);
            } else {
                rooms.swap(snapshot);
            }
        } else if (type == "room.delta") {
            auto id = p.at("roomId").get<std::string>();
            if (p.at("op") == "remove") {
                rooms.erase(id);
                if (id == room) {
                    if (!host && pending != "leave") {
                        bool hostOffline = p.value("reason", std::string{}) == "host_offline";
                        setError(hostOffline ? "lobby.host_offline" : "lobby.room_not_found");
                    }
                    clearRoom(true);
                }
            } else if (p.at("op") == "upsert") {
                auto const& item = p.at("room");
                item.at("roomName").get_ref<std::string const&>();
                if (item.at("roomId").get<std::string>() == id) rooms[id] = item;
            }
        } else if (type == "room.created" && req == "create" && pending == req) {
            detachedHostSession = 0;
            enterRoom(p.at("roomId").get<std::string>(), true);
            setPublished(true);
            if (!publication->lastRoom.empty() && publication->lastRoom != room) {
                publishNotice = tr("lobby.republished", room);
                logger.info("{}", publishNotice);
            }
            publication->lastRoom = room;
            advertised = std::exchange(inFlight, std::nullopt);
            refreshUpdate = Clock::now() + 60s;
        } else if (type == "room.join_approved" && req == "join" && pending == req && p.at("roomId") == requestedRoom) {
            auto peer = p.at("hostNetherNetId").get<uint64_t>();
            auto ttl  = std::chrono::seconds(std::clamp(p.at("ttlSec").get<int>(), 1, 86400));
            auto relays = relayServers(p);
            WorldJoin join{peer, p.at("roomName").get<std::string>(), p.at("worldName").get<std::string>(),
                           std::make_shared<bool>(false)};
            static uint64_t nextAttempt = 0;
            diag::guestAttempt = ++nextAttempt;
            enterRoom(requestedRoom, false);
            guestJoined = false;
            guestExited = false;
            guestFailed = false;
            joinCancelled = join.cancelled;
            if (strategy == ConnectionStrategy::RelayOnly && !hasTurnConfig) {
                setError("lobby.turn_required");
                *joinCancelled = true;
                return;
            }
            grantEnd = Clock::now() + ttl;
            router.applyRelayConfig(localId, std::move(relays));
            diag::event("join_approved guest={} host={} ttl={}", localId, peer, ttl.count());
            router.setJoinTarget(localId, peer, [weak = std::weak_ptr(socket), id = room](uint64_t actualId) {
                auto ws = weak.lock();
                return ws && ws->send(frame("room.bind_guest", {{"roomId", id}, {"guestNetherNetId", actualId}}, "bind_guest"));
            });
            worldJoin = std::move(join);
        } else if (!room.empty() && p.value("roomId", std::string{}) == room) {
            if (type == "room.updated" && host && inFlight && req == updateRequest) {
                advertised = std::exchange(inFlight, std::nullopt);
                updateRequest.clear();
                retryUpdate = {};
                syncError = {};
            } else if (type == "room.guest_bound" && !host) {
                auto previous = localId;
                localId = p.at("guestNetherNetId").get<uint64_t>();
                if (previous != localId) candidateWindows.clear();
                diag::event("guest_bound old={} new={}", previous, localId);
                logger.info(tr("lobby.bind_confirmed", localId));
            } else if (type == "room.peer_authorized" && host) {
                auto ttl = std::chrono::seconds(std::clamp(p.at("ttlSec").get<int>(), 1, 86400));
                auto guest = p.at("guestNetherNetId").get<uint64_t>();
                auto relays = relayServers(p);
                if (strategy == ConnectionStrategy::RelayOnly && !hasTurnConfig) {
                    setError("lobby.turn_required");
                    return;
                }
                router.applyRelayConfig(localId, std::move(relays));
                router.authorizeGuest(localId, guest, ttl);
                diag::event("peer_authorized host={} guest={} ttl={}", localId, guest, ttl.count());
                logger.info(tr("lobby.peer_authorized", guest, ttl.count(), xboxLobbyJoinability(), xboxBroadcastSetting()));
            } else if (type == "room.peer_left" && host) {
                auto guest = p.at("guestNetherNetId").get<uint64_t>();
                candidateWindows.erase(guest);
                router.revokeGuest(localId, guest);
                diag::event("peer_left host={} guest={}", localId, guest);
                logger.info(tr("lobby.peer_left", guest));
            } else if (type == "signal.deliver" && p.at("to") == localId) {
                receiveSignal(
                    p.at("from").get<uint64_t>(),
                    p.at("data").get_ref<std::string const&>(),
                    p.at("messageId").get_ref<std::string const&>()
                );
            } else if (type == "room.closed" || type == "room.left") {
                if (!host && pending != "leave" && !guestExited) {
                    if (p.value("reason", std::string{}) == "reservation_expired") setError("lobby.reservation_expired");
                    else if (type == "room.closed") setError("lobby.room_not_found");
                    else if (!guestJoined) setError("lobby.join_failed");
                }
                clearRoom(pending != "leave");
            }
        }
    }

    void receiveFrame(std::string const& bytes) {
        if (!ready) {
            receive(Json::parse(bytes));
            return;
        }
        try {
            receive(Json::parse(bytes));
        } catch (Json::exception const& error) {
            logger.warn(tr("lobby.invalid_frame", error.what()));
        }
    }

    void awaitReply(std::string_view request) {
        pending = request;
        requestDeadline = Clock::now() + 15s;
    }

    void tick() {
        auto now       = Clock::now();
        auto hosting   = network::getHostingNetworkId();
        if ((detachedGuest && guestExited) || (detachedHostSession &&
            (!publication || network::getHostingSession(localId) != detachedHostSession))) finishDetachedGame();
        auto transport = hosting ? hosting : router.uniqueLocalId();
        auto id        = transport.value_or(browseId);
        // 退档后沿用大厅身份。下次托管使用不同的 ID 时才重新登记。
        if (socket && room.empty() && pending.empty() && hosting && *hosting != localId) {
            disconnect();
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
                    {"playerName", lobbyPlayerName()},
                    {"mcVersion", gameVersion},
                    {"modVersion", version ? version->to_string() : ""},
                    {"protocolVersion", protocol}
            },
                "hello"
            );
            logger.info(tr("lobby.hello_queued", gameVersion, version ? version->to_string() : "", protocol));
            deadline = now + 15s;
        }
        switch (socket->poll()) {
        case WsClient::PollStatus::ConnectTimeout:
            throw LobbyError("lobby.connect_failed", "WebSocket connect timed out after 10 seconds");
        case WsClient::PollStatus::ServerClosed:
            throw LobbyError("lobby.server_closed", "WebSocket closed by remote server");
        case WsClient::PollStatus::ConnectionLost:
            throw LobbyError(ready ? "lobby.connection_lost" : "lobby.connect_failed", "WebSocket connection lost");
        case WsClient::PollStatus::WriteTimeout:
            throw LobbyError("lobby.send_queue_unavailable", "WebSocket write timed out after 5 seconds");
        case WsClient::PollStatus::Active:
            break;
        }
        if (socket->takeSendQueueError()) setError("lobby.send_queue_unavailable");
        if (socket->connected() && !connectionLogged) {
            connectionLogged = true;
            logger.info(tr("lobby.websocket_open"));
        }
        // 在消息之间检查预算，未处理的消息保留在原有的限量 FIFO 中。
        auto receiveUntil = Clock::now() + 2ms;
        std::string msg;
        for (int count = 0; count < 16 && socket->popReceived(msg); ++count) {
            receiveFrame(msg);
            if (Clock::now() >= receiveUntil) break;
        }
        if (ready && publication && room.empty() && pending.empty()) {
            if (network::getHostingSession(localId) != publication->session) {
                publication.reset();
            } else if (auto world = worldForRoomCreation(localId)) {
                publishWorld(publication->name, std::move(*world));
            }
        }
        if (host && pending.empty()) {
            if (!publication || network::getHostingSession(localId) != publication->session) {
                send("room.close", {{"roomId", room}}, "leave");
                awaitReply("leave");
            } else if (worldUpdates) {
                syncWorld(now);
            }
        }
        if (joinCancelled && guestFailed && !guestJoined && !*joinCancelled) {
            setError("lobby.join_failed");
            *joinCancelled = true;
        }
        if (joinCancelled && grantEnd != Clock::time_point{} && now >= grantEnd) {
            grantEnd = {};
            // 进世界后只撤销信令路由，保留大厅成员身份。
            if (guestJoined.load()) {
                router.clearJoinTarget();
            } else if (pending.empty() && !*joinCancelled && !guestExited.load()) {
                setError("lobby.grant_expired");
                *joinCancelled = true;
            }
        }
        // 有未完成请求时保留退出通知，直到当前尝试可以离房。
        if (joinCancelled && pending.empty() && (*joinCancelled || guestExited.load())) {
            diag::event("join_cleanup cancelled={} exit_event={} submitted={}",
                        *joinCancelled, guestExited.load(), joinSubmitted);
            joinSubmitted = false;
            *joinCancelled = true;
            worldJoin.reset();
            router.clearJoinTarget();
            send("room.leave", {{"roomId", room}}, "leave");
            awaitReply("leave");
        }
        if (!pending.empty() && now >= requestDeadline) {
            throw LobbyError("lobby.room_timeout", "Lobby room request timed out");
        }
        if (now >= deadline) {
            if (ready) throw LobbyError("lobby.connection_lost", "Lobby heartbeat timed out");
            throw LobbyError("lobby.connect_failed", "Lobby handshake timed out");
        }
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
        if (pending == "leave") candidateWindows.clear();
        for (auto it = candidateWindows.begin(); it != candidateWindows.end();) {
            auto current = it++;
            if (now >= current->second.until) releaseCandidates(current->first);
        }
    }

    void failed(std::string_view key, std::string const& reason) {
        // 只恢复已获确认且未主动关闭的发布，不复用旧房间的路由或客机授权。
        if (host && publication && !publication->lastRoom.empty()) detachedHostSession = publication->session;
        auto previous = std::move(publication);
        disconnect(true);
        if (previous && !previous->lastRoom.empty() && network::getHostingSession(localId) == previous->session) {
            publication = std::move(previous);
        }
        setError(key);
        logger.warn(tr("lobby.retry", config.signalingUrl, reason, retry.count()));
        nextConnect = Clock::now() + retry;
        retry       = std::min(retry * 2, std::chrono::milliseconds(30000));
    }
};

// 主循环和命令串行访问会话，NetherNet 出站只访问 WebSocket 自身的队列。
std::mutex             mutex;
std::shared_ptr<Lobby> lobby;
bool                   addressConfigured = false;
Clock::time_point      nextTick{};
ll::event::ListenerPtr commandListener;
ll::event::ListenerPtr startJoinListener, joinLevelListener, cancelJoinListener, exitLevelListener;

void disconnectLobby() {
    std::lock_guard lock(mutex);
    if (!lobby) return;
    lobby->disconnect();
    lobby.reset();
}

void tickLobby(ClientInstance& client) {
    auto now = Clock::now();
    if (now < nextTick) return;
    nextTick = now + 50ms;

    std::unique_lock lock(mutex);
    if (!lobby) return;
    // 页面和表单会从其他线程读取状态，只在客户端线程访问玩家对象。
    lobby->hasLocalPlayer = client.getLocalPlayer() != nullptr;
    try {
        lobby->tick();
        if (lobby->joinSubmitted && !lobby->hasLocalPlayer && guestClient.load() == &client) {
            auto& stack = client.getMainSceneStackInterface();
            auto screen = stack.isEmpty() ? std::string("<empty>") : stack.getScreenName();
            if (screen != lobby->lastJoinScreen) {
                diag::event("join_screen name={}", screen);
                lobby->lastJoinScreen = std::move(screen);
            }
        }
        auto join = std::exchange(lobby->worldJoin, std::nullopt);
        if (join) {
            diag::event("join_dequeued host={} cancelled={}", join->hostId, *join->cancelled);
            if (client.getLocalPlayer()) {
                lobby->setError("lobby.join_from_menu");
                *join->cancelled = true;
                return;
            }
            guestClient = &client;
            lock.unlock();
            logger.info(tr("lobby.join_world", join->worldName, join->hostId));
            diag::event("join_native_enter host={} entry=startExternalNetworkWorld", join->hostId);
            try {
                join->start(client);
            } catch (...) {
                // 原版启动异常只结束本次申请，保留可用的大厅连接。
                lock.lock();
                if (lobby && lobby->joinCancelled == join->cancelled) {
                    lobby->setError("lobby.join_failed");
                    *join->cancelled = true;
                    diag::write("join_native_start_failed");
                }
                return;
            }
            lock.lock();
            bool current = lobby && lobby->joinCancelled == join->cancelled;
            if (current) lobby->joinSubmitted = !*join->cancelled && !guestExited.load();
            diag::event("join_native_return host={} current={} cancelled={} exit_event={}",
                        join->hostId, current, *join->cancelled, guestExited.load());
        }
    } catch (LobbyError const& error) {
        lobby->failed(error.key, error.what());
    } catch (winrt::hresult_error const& error) {
        if (!lock.owns_lock()) lock.lock();
        if (!lobby) return;
        lobby->failed(lobby->ready ? "lobby.request_failed" : "lobby.connect_failed",
                      fmt::format("{} (0x{:08X})", winrt::to_string(error.message()),
                                  static_cast<uint32_t>(error.code().value)));
    } catch (std::exception const& error) {
        if (!lock.owns_lock()) lock.lock();
        if (!lobby) return;
        lobby->failed(lobby->ready ? "lobby.request_failed" : "lobby.connect_failed", error.what());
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
    if (this->isPrimaryClient()) {
        if (isInitFinished) initializeGameLanguage();
        ui::updateLobbyPage();
        tickLobby(*this);
    }
    return updated;
}

LL_TYPE_INSTANCE_HOOK(
    GuestJoinDisconnectHook,
    ll::memory::HookPriority::Normal,
    ClientNetworkHandler,
    &ClientNetworkHandler::$onDisconnect,
    void,
    NetworkIdentifier const&         source,
    Connection::DisconnectFailReason reason,
    Connection::DisconnectionStage   stage,
    std::string const&               message,
    std::string const&               body,
    bool                             skipMessage,
    std::string const&               telemetry
) {
    using Reason = Connection::DisconnectFailReason;
    bool denied = reason == Reason::NotAllowed || reason == Reason::SessionAccessDenied
               || reason == Reason::NetherNetIdentityNotAllowed;
    bool joining = guestClient.load() == &this->mClient;
    if (joining || source.mType == NetworkIdentifier::Type::NetherNet) {
        diag::event("client_disconnect reason={} stage={} joining={}", static_cast<int>(reason), static_cast<int>(stage), joining);
    }
    if (joining && source.mType == NetworkIdentifier::Type::NetherNet) {
        if (!guestJoined.load() && !guestExited.load()) guestFailed = true;
        guestExited = true;
    }
    if ((joining && (denied || !this->mIsLoggedIn))
        || (denied && source.mType == NetworkIdentifier::Type::NetherNet)) {
        auto key = denied && joining ? "lobby.join_access_denied" : "lobby.join_disconnected";
        logger.warn(tr(key, static_cast<int>(reason), magic_enum::enum_name(stage)));
    }
    origin(source, reason, stage, message, body, skipMessage, telemetry);
}

using LobbyUpdateHookRegistrar = diag::ObservedRegistrar<
    BEDLINK_OBSERVE(LobbyUpdateHook), BEDLINK_OBSERVE(GuestJoinDisconnectHook)>;

std::string_view roomCreationBlockedKey(Lobby const* lobby, uint64_t& session) {
    if (!lobby || !lobby->ready) return "lobby.offline";
    if (!lobby->pending.empty() || !lobby->room.empty()) return "lobby.room_state";
    session = network::getHostingSession(lobby->localId);
    if (!session) return "lobby.need_transport";
    return {};
}

int localWorldCapacity(uint64_t hostId, bool hasLocalPlayer) {
    return hasLocalPlayer ? network::getHostingPlayerLimit(hostId) : 0;
}

std::optional<network::WorldAnnouncement> worldForRoomCreation(uint64_t hostId) {
    if (auto world = network::getWorldAnnouncement(hostId)) return world;

    // 设置页可以暂停世界更新，此时从房主客户端读取创建请求所需的信息。
    auto client = ll::service::getClientInstance();
    auto* local = client ? client->getLocalPlayer() : nullptr;
    auto capacity = localWorldCapacity(hostId, local != nullptr);
    if (capacity <= 0) return std::nullopt;
    auto& level = local->getLevel();
    network::WorldAnnouncement world{};
    world.name = level.getLevelData().mLevelName.get();
    if (world.name.empty()) world.name = tr("lobby.local_world");
    world.mode = magic_enum::enum_name(level.getDefaultGameType());
    auto const& players = level.getPlayerList();
    world.players = std::max(1, static_cast<int>(players.size()));
    for (auto const& [uuid, player] : players) {
        if (!player.mName.get().empty()) world.playerNames.push_back(player.mName.get());
    }
    if (players.empty() && !local->mName.get().empty()) world.playerNames.push_back(local->mName.get());
    std::ranges::sort(world.playerNames);
    world.capacity = capacity;
    return world;
}

std::string_view requestRoom(std::string_view command, std::string const& arg) try {
    std::lock_guard lock(mutex);
    if (command == "create") {
        uint64_t session = 0;
        if (auto key = roomCreationBlockedKey(lobby.get(), session); !key.empty()) return key;
        auto world = worldForRoomCreation(lobby->localId);
        if (!world) return "lobby.need_announcement";
        lobby->publishWorld(arg, std::move(*world));
        lobby->publication = Publication{session, arg, {}};
        return {};
    }
    if (!lobby || !lobby->ready) {
        return "lobby.offline";
    }
    auto& s = *lobby;
    bool hasRoom = !s.room.empty();
    if ((command == "cancel_join" || command == "leave") && s.pending == "join") {
        if (command == "cancel_join" && arg != s.requestedRoom) return "lobby.room_state";
        // 同一连接按顺序处理申请和退房。晚到的批准不会进入原版加载流程。
        s.send("room.leave", {{"roomId", s.requestedRoom}}, "leave");
        s.room = std::exchange(s.requestedRoom, {});
        s.awaitReply("leave");
        return {};
    }
    if (command == "cancel_join") {
        if (s.host || !s.joinCancelled || guestJoined || s.room != arg) return "lobby.room_state";
        *s.joinCancelled = true;
        return {};
    }
    if (!s.pending.empty() || (command == "leave" && !hasRoom) || (command != "leave" && hasRoom)) {
        return "lobby.room_state";
    }
    if (command == "join") {
        auto client = ll::service::getClientInstance();
        if (s.detachedGuest || !client || client->getLocalPlayer()) return "lobby.join_from_menu";
        s.strategy = parseStrategy(config.connectionStrategy);
        s.send(
            "room.join_request",
            {
                {"relayOnly", s.strategy == ConnectionStrategy::RelayOnly},
                {"roomId",           arg       },
                {"guestNetherNetId", s.localId },
                {"protocolVersion",  s.protocol}
        },
            command
        );
        s.requestedRoom = arg;
    } else {
        if (!s.host) diag::write("guest_leave_requested");
        if (s.host && s.publication) s.setPublished(false);
        s.publication.reset();
        s.send(
            s.host ? "room.close" : "room.leave",
            {
                {"roomId", s.room}
        },
            command
        );
    }
    s.awaitReply(command);
    s.serverError.clear();
    return {};
} catch (LobbyError const& error) {
    logger.warn(tr("lobby.error", error.what()));
    return error.key;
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
    cmd.overload().execute([](CommandOrigin const&, CommandOutput& out) {
        if (!ui::openLobbyCommandForm()) out.error(tr("form.local_world"));
    });
    cmd.overload().text("settings").execute([] { ui::openLobbySettings(); });
    cmd.overload().text("connect").execute([](CommandOrigin const&, CommandOutput& out) {
        auto status = connectLobby();
        if (status == "page.unconfigured") out.error(tr(status));
        else out.success(tr(status));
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

void notifyGuestConnectFailed(uint64_t hostId) {
    if (!guestJoined && network::SignalingRouter::getInstance().isJoiningHost(hostId)) guestFailed = true;
}

std::string_view connectLobby() {
    std::lock_guard lock(mutex);
    if (!addressConfigured) return "page.unconfigured";
    if (!lobby) lobby = std::make_shared<Lobby>();
    if (lobby->ready) return "lobby.online";
    if (!lobby->socket) {
        lobby->nextConnect = {};
        lobby->serverError.clear();
    }
    return "lobby.connecting";
}

nlohmann::json lobbyPageState() {
    std::lock_guard lock(mutex);
    auto rooms = Json::array();
    if (lobby) for (auto const& [_, room] : lobby->rooms) rooms.push_back(room);
    std::string status = lobby ? (lobby->ready ? "online" : "connecting")
                               : (addressConfigured ? "offline" : "unconfigured");
    std::string retryMessage;
    if (lobby && !lobby->socket && !lobby->serverError.empty()) {
        auto seconds = std::chrono::ceil<std::chrono::seconds>(lobby->nextConnect - Clock::now()).count();
        if (seconds > 0) {
            retryMessage = tr("page.retry_in", seconds);
            status = "retrying";
        }
    }
    uint64_t session = 0;
    auto blockedKey = roomCreationBlockedKey(lobby.get(), session);
    if (blockedKey.empty() && !network::getWorldAnnouncement(lobby->localId)
        && localWorldCapacity(lobby->localId, lobby->hasLocalPlayer) <= 0) {
        blockedKey = "lobby.need_announcement";
    }
    std::string createBlockedReason;
    if (blockedKey == "lobby.offline") {
        createBlockedReason = retryMessage.empty() ? std::string(tr("page." + status)) : retryMessage;
    } else if (blockedKey == "lobby.room_state" && !lobby->pending.empty()) {
        createBlockedReason = tr(lobby->pending == "create" ? "page.creating_room" : "form.pending");
    } else if (!blockedKey.empty()) {
        createBlockedReason = tr(blockedKey);
    }

    std::string error = lobby ? lobby->serverError : "";
    if (lobby && error.empty() && !lobby->syncError.empty()) error = tr(lobby->syncError);

    std::string_view roomStatus = "diag_no_room";
    if (lobby) {
        if (lobby->detachedGuest) roomStatus = "diag_detached";
        else if (lobby->pending == "create") roomStatus = "creating_room";
        else if (lobby->pending == "join") roomStatus = "diag_joining";
        else if (lobby->pending == "leave") roomStatus = "diag_leaving";
        else if (!lobby->room.empty()) roomStatus = lobby->host ? "room_active" : "diag_guest";
    }
    Json diagnostics{
        {"protocol", lobby ? lobby->protocol : ll::getNetworkProtocolVersion()},
        {"lastError", lastErrorKey.empty() ? std::string_view{} : tr(lastErrorKey)},
        {"roomStatus", roomStatus},
        {"hasTurnConfig", lobby && lobby->hasTurnConfig}
    };
    return {{"rooms", std::move(rooms)}, {"room", lobby ? lobby->room : ""}, {"pending", lobby && !lobby->pending.empty()},
            {"host", lobby && lobby->host},
            {"joiningRoom", lobby && lobby->pending == "join" ? lobby->requestedRoom : ""},
            {"strategy", parseStrategy(config.connectionStrategy) == ConnectionStrategy::Auto ? "auto" : config.connectionStrategy},
            {"joinSubmitted", lobby && lobby->joinSubmitted && !guestExited.load() && lobby->pending.empty()},
            {"canCreate", blockedKey.empty()}, {"createBlockedReason", std::move(createBlockedReason)},
            {"publishNotice", lobby ? lobby->publishNotice : ""},
            {"error", std::move(error)}, {"status", status}, {"retryMessage", retryMessage},
            {"diagnostics", std::move(diagnostics)},
            {"address", addressConfigured ? config.signalingUrl : ""}, {"autoConnect", config.autoConnect},
            {"lobbyRttMs", lobby ? lobby->lobbyRttMs : Json(nullptr)}};
}

std::string lobbyPageAction(std::string const& action, std::string const& argument) {
    if (action == "connect") {
        auto status = connectLobby();
        return status == "page.unconfigured" ? std::string(tr(status)) : std::string{};
    }
    if (action == "disconnect") {
        disconnectLobby();
        return {};
    }
    if (action != "join" && action != "cancel_join" && action != "leave" && action != "create")
        return std::string(tr("lobby.room_state"));
    if (action == "create" && argument.empty()) return std::string(tr("lobby.room_name_required"));
    auto error = requestRoom(action, argument);
    return error.empty() ? std::string{} : std::string(tr(error));
}

std::string resolveLobbyAddress(std::string_view address) {
    constexpr std::string_view whitespace = " \t\r\n";
    auto first = address.find_first_not_of(whitespace);
    if (first == std::string_view::npos) return std::string(kDefaultSignalingUrl);
    auto last = address.find_last_not_of(whitespace);
    return std::string(address.substr(first, last - first + 1));
}

bool validLobbyAddress(std::wstring const& address) {
    if ((_wcsnicmp(address.c_str(), L"ws://", 5) && _wcsnicmp(address.c_str(), L"wss://", 6))
        || address.find_first_of(L" \t\r\n#") != std::wstring::npos)
        return false;
    try {
        winrt::Windows::Foundation::Uri uri(address);
        auto host = uri.Host();
        return (uri.SchemeName() == L"ws" || uri.SchemeName() == L"wss") && !host.empty()
            && _wcsicmp(host.c_str(), L"lobby.example.com") != 0;
    } catch (winrt::hresult_error const&) {
        return false;
    }
}

bool applyLobbySettings(std::string const& rawUrl, bool autoConnect, std::string const& strategy) {
    std::lock_guard lock(mutex);
    auto url = resolveLobbyAddress(rawUrl);
    auto selected = strategy.empty() ? config.connectionStrategy : strategy;
    if (parseStrategy(selected) == ConnectionStrategy::Auto) selected = "auto";
    bool addressChanged = url != config.signalingUrl;
    if (addressChanged || autoConnect != config.autoConnect || selected != config.connectionStrategy) {
        if (!ConfigManager::getInstance().saveLobbySettings(url, autoConnect, selected)) return false;
    }
    addressConfigured = true;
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
    auto& bus = ll::event::EventBus::getInstance();
    startJoinListener = bus.emplaceListener<ll::event::ClientStartJoinLevelEvent>([](auto& event) {
        if (guestClient.load() == &event.self()) diag::write("client_start_join_level");
    });
    joinLevelListener = bus.emplaceListener<ll::event::ClientJoinLevelEvent>([](auto& event) {
        if (guestClient.load() != &event.self()) return;
        guestJoined = true;
        diag::write("client_join_level");
    });
    auto guestEnded = [](auto& event, std::string_view stage) {
        // 退出时实例可能正在析构，只比对发起入房的客户端地址。
        if (auto* joiningClient = guestClient.load(); joiningClient && joiningClient == &event.self()) {
            diag::write(stage);
            if (!guestExited.exchange(true)) logger.info(tr("lobby.guest_exit"));
        }
    };
    cancelJoinListener = bus.emplaceListener<ll::event::ClientCancelJoinLevelEvent>(
        [guestEnded](auto& event) { guestEnded(event, "client_cancel_join_level"); }
    );
    exitLevelListener = bus.emplaceListener<ll::event::ClientExitLevelEvent>(
        [guestEnded](auto& event) { guestEnded(event, "client_exit_level"); }
    );
    commandListener = ll::event::EventBus::getInstance().emplaceListener<ll::event::ClientCommandRegisterEvent>(
        [](ll::event::ClientCommandRegisterEvent& event) {
            if (event.commandRegistry().findCommand("bedlink")) return;
            registerCommands();
            logger.info(tr("lobby.commands_registered"));
        }
    );
    std::lock_guard lock(mutex);
    auto resolved = resolveLobbyAddress(config.signalingUrl);
    if (resolved != config.signalingUrl) {
        if (!ConfigManager::getInstance().saveLobbySettings(resolved, config.autoConnect, config.connectionStrategy)) {
            config.signalingUrl = resolved;
        }
    }
    addressConfigured = validLobbyAddress(std::wstring(winrt::to_hstring(config.signalingUrl)));
    if (config.autoConnect && addressConfigured && !lobby) {
        logger.info(tr("lobby.auto_connect", config.signalingUrl));
        lobby = std::make_shared<Lobby>();
    } else if (!config.autoConnect) {
        logger.info(tr("lobby.auto_connect_disabled"));
    }
}

void disableLobby() {
    LobbyUpdateHookRegistrar::unhook();
    auto& bus = ll::event::EventBus::getInstance();
    bus.removeListener(startJoinListener);
    bus.removeListener(joinLevelListener);
    startJoinListener.reset();
    joinLevelListener.reset();
    bus.removeListener(cancelJoinListener);
    bus.removeListener(exitLevelListener);
    cancelJoinListener.reset();
    exitLevelListener.reset();
    if (commandListener) {
        ll::event::EventBus::getInstance().removeListener(commandListener);
        commandListener.reset();
    }
    disconnectLobby();
}

} // namespace bedlink::signaling
