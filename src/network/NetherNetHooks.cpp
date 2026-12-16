#include "network/NetherNetHooks.h"

#include "mod/Global.h"
#include "network/SignalingRouter.h"
#include "signaling/LobbyClient.h"

#include "mod/HookDiagnostics.h"
#include "ll/api/service/Bedrock.h"
#include "ll/api/thread/ServerThreadExecutor.h"

#include "mc/deps/core/threading/IAsyncResult.h"
#include "mc/deps/identity/edu_common/MessToken.h"
#include "mc/deps/nether_net/NetworkSession.h"
#include "mc/deps/nether_net/SimpleNetworkInterfaceImpl.h"
#include "mc/external/webrtc/PeerConnectionInterface.h"
#include "mc/network/ClientNetherNetConnector.h"
#include "mc/network/ConnectionDefinition.h"
#include "mc/network/GameConnectionInfo.h"
#include "mc/network/GamePublishSetting.h"
#include "mc/network/NetherNetTransportFactory.h"
#include "mc/network/ServerNetworkHandler.h"
#include "mc/network/NetworkIdentifier.h"
#include "mc/network/NetworkSystem.h"
#include "mc/network/NetworkPeer.h"
#include "mc/server/AllowList.h"
#include "mc/world/actor/player/Player.h"
#include "mc/world/level/Level.h"
#include "mc/world/level/storage/LevelData.h"
#include "mc/network/ServerNetherNetConnector.h"

#include <atomic>
#include <algorithm>
#include <chrono>
#include <magic_enum/magic_enum.hpp>
#include <mutex>
#include <utility>

namespace bedlink::network {

namespace {

// 0 表示当前未托管
std::atomic<uint64_t> gHostingId{0};
std::mutex announcementMutex;
uint64_t hostingSession = 0;
int hostingPlayerLimit = 0;
std::optional<WorldAnnouncement> announcement;
std::optional<bool> pendingBroadcast;

void applyPendingBroadcast(ServerNetworkHandler& handler) {
    using Mode = Social::GamePublishSetting;
    struct BroadcastState {
        uint64_t session;
        Bedrock::NonOwnerPointer<ILevel> level;
        Mode original;
    };
    static std::optional<BroadcastState> saved;
    auto const& current = handler.mLevel.get();
    auto* level = current.get();
    if (!level) return;

    uint64_t session;
    bool published;
    {
        std::lock_guard lock(announcementMutex);
        if (!pendingBroadcast) return;
        session = hostingSession;
        published = *pendingBroadcast;
        pendingBroadcast.reset();
    }
    auto before = level->getXBLBroadcastMode();
    auto target = Mode::Public;
    if (published) {
        if (!level->isMultiplayerGame() || before == Mode::NoMultiPlay || before == Mode::Public) {
            logger.info(tr("network.broadcast_unchanged", magic_enum::enum_name(before), level->isMultiplayerGame()));
            return;
        }
        saved = BroadcastState{session, current, before};
    } else {
        if (!saved || saved->session != session) return;
        auto previous = std::exchange(saved, std::nullopt);
        // 只还原同一世界，保留房主在发布期间手动更改的范围。
        if (previous->level.get() != level || before != Mode::Public) return;
        target = previous->original;
    }
    // 只改当前广播模式，不写入存档的 BroadcastIntent，也不改变玩家认证规则。
    level->setXBLBroadcastMode(target);
    handler.updateServerAnnouncement();
    logger.info(tr("network.broadcast_changed", magic_enum::enum_name(before),
                   magic_enum::enum_name(level->getXBLBroadcastMode())));
}

void sampleWorld(uint64_t id, ILevel& level, ServerNetworkHandler* handler) {
    std::string world = level.getLevelData().mLevelName.get();
    if (world.empty() && handler) world = handler->mServerName.get();
    if (world.empty()) world = tr("lobby.local_world");
    int capacity = handler ? handler->mMaxNumPlayers : getHostingPlayerLimit(id);
    if (capacity <= 0) return;
    WorldAnnouncement current{std::move(world), std::string(magic_enum::enum_name(level.getDefaultGameType())),
                              level.getActivePlayerCount(), capacity, {}, {}};
    level.forEachPlayer([&](Player& player) {
        auto const& name = player.mName.get();
        if (!name.empty()) current.playerNames.push_back(name);
        auto const& address = player.getNetworkIdentifier();
        if (address.mType == NetworkIdentifier::Type::NetherNet) {
            if (auto peer = toP2PId(address.mNetherNetId)) current.peers.push_back(*peer);
        }
        return true;
    });
    std::ranges::sort(current.peers);
    std::ranges::sort(current.playerNames);
    std::lock_guard lock(announcementMutex);
    if (id != gHostingId.load()) return;
    hostingPlayerLimit = capacity;
    announcement = std::move(current);
}

LL_TYPE_INSTANCE_HOOK(
    HostWorldTickHook, ll::memory::HookPriority::Normal, ServerNetworkHandler,
    &ServerNetworkHandler::$onTick, void
) {
    origin();
    auto id = gHostingId.load();
    if (!id) return;
    using Clock = std::chrono::steady_clock;
    static thread_local Clock::time_point nextSample{};
    auto now = Clock::now();
    if (now < nextSample) return;
    nextSample = now + std::chrono::seconds(1);
    applyPendingBroadcast(*this);
    refreshWorldAnnouncement();
}

// /setmaxplayers 写入实际生效的上限后会立即刷新原版世界公告。
LL_TYPE_INSTANCE_HOOK(
    HostAnnouncementHook, ll::memory::HookPriority::Normal, ServerNetworkHandler,
    &ServerNetworkHandler::updateServerAnnouncement, void
) {
    origin();
    auto id = gHostingId.load();
    if (id && this->mMaxNumPlayers != getHostingPlayerLimit(id)) {
        if (auto level = this->mLevel.get().get()) sampleWorld(id, *level, this);
    }
}

// 保留原版释放器，按本地 P2P ID 登记句柄。
LL_TYPE_INSTANCE_HOOK(
    CreateTransportHook,
    ll::memory::HookPriority::Normal,
    NetherNetTransportFactory,
    &NetherNetTransportFactory::$createTransport,
    TransportPtr,
    NetherNet::NetworkID const&                       id,
    NetherNet::INetherNetTransportInterfaceCallbacks* callbacks
) {
    auto transport = origin(id, callbacks);
    auto localId = toP2PId(id);
    if (transport && localId) {
        return SignalingRouter::getInstance().trackTransport(std::move(transport), *localId);
    }
    return transport;
}

// 将游戏设置的原生信令接口包装为双路路由信令。
LL_TYPE_INSTANCE_HOOK(
    SetSignalingInterfaceHook,
    ll::memory::HookPriority::Normal,
    NetherNet::SimpleNetworkInterfaceImpl,
    &NetherNet::SimpleNetworkInterfaceImpl::$SetSignalingInterface,
    void,
    std::shared_ptr<NetherNet::ISignalingInterface> const& signaling
) {
    // 客户端的虚表入口接收 Transport 基类子对象，使用 LL 的多继承 this 调整。
    Transport* transport = thisFor<Transport>();
    auto       binding   = SignalingRouter::getInstance().findTransport(transport);
    if (!binding) {
        origin(signaling);
        return;
    }
    std::lock_guard lock(binding->mutex);
    origin(binding->wrap(signaling));
}

// 合并保护活跃 BedLink 会话期间的中继配置：保留原版 TURN，同时拦截原版空列表覆盖。
LL_TYPE_INSTANCE_HOOK(
    SetRelayConfigHook,
    ll::memory::HookPriority::Normal,
    NetherNet::SimpleNetworkInterfaceImpl,
    &NetherNet::SimpleNetworkInterfaceImpl::$SetRelayConfig,
    void,
    std::vector<NetherNet::StunRelayServer> const& config
) {
    auto&      router    = SignalingRouter::getInstance();
    Transport* transport = thisFor<Transport>();
    auto       binding   = router.findTransport(transport);
    if (!binding) {
        router.cacheUnboundNativeRelay(transport, config);
        origin(config);
        return;
    }
    std::lock_guard lock(binding->mutex);
    if (binding->applyingRelay) {
        origin(config);
        return;
    }
    auto nativeStats = summarizeRelayServers(config);
    if (auto bedlink = router.getBedLinkRelayConfig(binding->localId)) {
        if (config.empty()) {
            logger.info(tr(
                "network.relay_blocked",
                binding->localId,
                nativeStats.total,
                nativeStats.stun,
                nativeStats.turn,
                nativeStats.withCredentials
            ));
            return;
        }
        binding->nativeRelayConfig = config;
        auto merged                = mergeRelayServers(*bedlink, config);
        auto mergedStats           = summarizeRelayServers(merged);
        logger.info(tr(
            "network.relay_merged",
            binding->localId,
            nativeStats.total,
            nativeStats.stun,
            nativeStats.turn,
            nativeStats.withCredentials,
            mergedStats.total,
            mergedStats.stun,
            mergedStats.turn,
            mergedStats.withCredentials
        ));
        origin(merged);
        return;
    }
    binding->nativeRelayConfig = config;
    logger.info(tr(
        "network.relay_native",
        binding->localId,
        nativeStats.total,
        nativeStats.stun,
        nativeStats.turn,
        nativeStats.withCredentials
    ));
    origin(config);
}

LL_TYPE_INSTANCE_HOOK(
    ServerHostHook,
    ll::memory::HookPriority::Normal,
    ServerNetherNetConnector,
    &ServerNetherNetConnector::$host,
    bool,
    ConnectionDefinition const& definition,
    PrivateKeyManager const&    keys
) {
    // 原版禁用 Trickle ICE 时，房主创建 PeerConnection 前会清空 STUN/TURN 列表，导致跨网 NAT 无法走中继。
    ConnectionDefinition adjusted           = definition;
    bool const           originallyDisabled = definition.disableTrickleIce;
    adjusted.disableTrickleIce              = false;
    bool ok                                 = origin(adjusted, keys);
    if (ok) {
        if (auto id = toP2PId(this->mNetworkID.get())) {
            {
                std::lock_guard lock(announcementMutex);
                announcement.reset();
                hostingPlayerLimit = definition.maxNumPlayers;
                pendingBroadcast.reset();
                ++hostingSession;
                gHostingId = *id;
            }
            diag::event("host_started host={} world={} originally_disabled={}", *id, getHostingSession(*id), originallyDisabled);
            logger.info(tr("network.host_started", *id, originallyDisabled));
        }
    }
    return ok;
}

LL_TYPE_INSTANCE_HOOK(
    ServerDisconnectHook,
    ll::memory::HookPriority::Normal,
    ServerNetherNetConnector,
    &ServerNetherNetConnector::$disconnect,
    void
) {
    auto id = toP2PId(this->mNetworkID.get());
    if (id) {
        std::lock_guard lock(announcementMutex);
        if (gHostingId == *id) {
            gHostingId = 0;
            announcement.reset();
            diag::event("host_stopped host={} world={}", *id, hostingSession);
            logger.info(tr("network.host_stopped"));
        }
    }
    origin();
}

LL_TYPE_INSTANCE_HOOK(
    GuestConnectHook,
    ll::memory::HookPriority::Normal,
    ClientNetherNetConnector,
    &ClientNetherNetConnector::$connect,
    bool,
    Social::GameConnectionInfo const& primary,
    Social::GameConnectionInfo const& backup,
    std::shared_ptr<NetherNet::IIdentityAssertionGenerator> identity
) {
    auto& router = SignalingRouter::getInstance();
    auto host    = toP2PId(primary.mNetherNetId.get());
    auto local   = toP2PId(this->mNetworkID.get());
    if (!host || !local || !router.isJoiningHost(*host)) {
        if (diag::guestAttempt.load()) {
            diag::event("guest_connect_passthrough has_host={} has_local={} host={}",
                        host.has_value(), local.has_value(), host.value_or(0));
        }
        return origin(primary, backup, std::move(identity));
    }
    diag::event("guest_connect_enter guest={} host={}", *local, *host);
    if (!router.bindGuestTransport(*local, *host, this->mTransport.get())) {
        diag::write("guest_transport_bind_failed");
        signaling::notifyGuestConnectFailed(*host);
        return false;
    }

    // 原版选定传输层后会禁用 Trickle ICE，导致客机创建 PeerConnection 时清空 STUN/TURN 列表。
    Social::GameConnectionInfo connection(primary);
    connection.mDisableTrickleIce = false;
    bool hasIdentityGenerator = static_cast<bool>(identity);
    bool result = origin(connection, backup, std::move(identity));
    if (!result) signaling::notifyGuestConnectFailed(*host);
    diag::event("guest_connect guest={} host={} started={}", *local, *host, result);
    logger.info(tr("network.connect_result", result, hasIdentityGenerator, primary.mDisableTrickleIce));
    return result;
}

LL_TYPE_INSTANCE_HOOK(
    GuestResponseHook,
    ll::memory::HookPriority::Normal,
    ClientNetherNetConnector,
    &ClientNetherNetConnector::$OnSessionResponse,
    Bedrock::Threading::Async<bool>,
    NetherNet::NetworkID remote,
    uint64               sessionId,
    std::string_view     assertion,
    std::string_view     fingerprintJson,
    bool                 isLan
) {
    auto host = toP2PId(remote);
    auto response = origin(std::move(remote), sessionId, assertion, fingerprintJson, isLan);
    if (host && SignalingRouter::getInstance().isJoiningHost(*host)) {
        // 不等待异步校验，也不占用游戏的完成回调。
        auto const& result = response.mResult;
        auto status = result ? result->getStatus() : Bedrock::Threading::AsyncStatus::Error;
        if (status == Bedrock::Threading::AsyncStatus::Completed) {
            logger.info(tr("network.guest_response", *host, result->getResult()));
        } else {
            logger.info(tr("network.guest_response_status", *host, magic_enum::enum_name(status)));
        }
    }
    return response;
}

LL_TYPE_INSTANCE_HOOK(
    GuestOpenHook,
    ll::memory::HookPriority::Normal,
    ClientNetherNetConnector,
    &ClientNetherNetConnector::$OnSessionOpen,
    void,
    NetherNet::NetworkID remote,
    uint64               sessionId,
    std::string_view     data,
    bool                 isLan
) {
    auto host = toP2PId(remote);
    if (host && SignalingRouter::getInstance().isJoiningHost(*host)) {
        diag::event("guest_open host={}", *host);
        logger.info(tr("network.guest_open", *host));
    }
    origin(std::move(remote), sessionId, data, isLan);
}

LL_TYPE_INSTANCE_HOOK(
    GuestConnectionClosedHook,
    ll::memory::HookPriority::Normal,
    NetworkSystem,
    &NetworkSystem::$onConnectionClosed,
    void,
    NetworkIdentifier const&         id,
    Connection::DisconnectFailReason reason,
    std::string const&               message,
    std::string const&               body,
    bool                             skipMessage,
    ::Json::Value const&             summary
) {
    if (id.mType == NetworkIdentifier::Type::NetherNet) {
        auto host = toP2PId(id.mNetherNetId);
        auto localHost = gHostingId.load();
        bool joining = host && SignalingRouter::getInstance().isJoiningHost(*host);
        diag::event("connection_closed local_host={} world={} remote={} joining={} reason={}",
                    localHost, getHostingSession(localHost), host.value_or(0), joining, static_cast<int>(reason));
        if (auto* peer = this->getPeerForUser(id)) {
            auto status = peer->getNetworkStatus();
            diag::event(
                "connection_peer_status remote={} ice_state={} using_relay={} ping_ms={} sent_bytes={} received_bytes={} packet_loss={}",
                host.value_or(0),
                status.mICEState,
                status.mUsingRelays,
                status.mCurrentPing.get().count(),
                status.mTotalBytesSent,
                status.mTotalBytesReceived,
                status.mAveragePacketLoss
            );
        } else {
            diag::event("connection_peer_status remote={} unavailable=true", host.value_or(0));
        }
        if (joining) {
            logger.warn(tr("network.guest_closed", *host, static_cast<int>(reason)));
        }
    }
    origin(id, reason, message, body, skipMessage, summary);
}

LL_TYPE_INSTANCE_HOOK(
    IceConnectionStateHook,
    ll::memory::HookPriority::Normal,
    NetherNet::NetworkSession,
    &NetherNet::NetworkSession::onIceConnectionChange,
    void,
    webrtc::PeerConnectionInterface::IceConnectionState newState
) {
    if (diag::guestAttempt.load() || gHostingId.load()) {
        diag::event(
            "ice_connection_state session={} state={} value={}",
            static_cast<void*>(this),
            magic_enum::enum_name(newState),
            static_cast<int>(newState)
        );
    }
    origin(newState);
}

// 分别观察会话建立、Login 分派和断开请求；这些事件都不代表另一端已确认。
LL_TYPE_INSTANCE_HOOK(
    HostOpenHook,
    ll::memory::HookPriority::Normal,
    ServerNetherNetConnector,
    &ServerNetherNetConnector::$OnSessionOpen,
    void,
    NetherNet::NetworkID remote,
    uint64               sessionId,
    std::string_view     assertion,
    bool                 isLan
) {
    auto host = gHostingId.load();
    diag::event("host_open host={} world={} guest={} lan={}", host, getHostingSession(host), toP2PId(remote).value_or(0), isLan);
    origin(std::move(remote), sessionId, assertion, isLan);
}

uint64_t diagnosticPeer(NetworkIdentifier const& id) {
    if (id.mType != NetworkIdentifier::Type::NetherNet) return 0;
    return toP2PId(id.mNetherNetId).value_or(0);
}

using LoginHandler = void (ServerNetworkHandler::*)(NetworkIdentifier const&, std::shared_ptr<LoginPacket>);
LL_TYPE_INSTANCE_HOOK(
    HostLoginReceivedHook,
    ll::memory::HookPriority::Normal,
    ServerNetworkHandler,
    static_cast<LoginHandler>(&ServerNetworkHandler::$handle),
    void,
    NetworkIdentifier const& source,
    std::shared_ptr<LoginPacket> packet
) {
    auto host = gHostingId.load();
    diag::event("login_received host={} world={} guest={} type={}", host, getHostingSession(host),
                diagnosticPeer(source), static_cast<int>(source.mType));
    origin(source, std::move(packet));
}

LL_TYPE_INSTANCE_HOOK(
    HostDisconnectRequestedHook,
    ll::memory::HookPriority::Normal,
    ServerNetworkHandler,
    &ServerNetworkHandler::disconnectClientWithMessage,
    void,
    NetworkIdentifier const& id,
    SubClientId subId,
    Connection::DisconnectFailReason reason,
    std::string const& message,
    std::optional<std::string> filteredMessage
) {
    auto host = gHostingId.load();
    diag::event("disconnect_requested host={} world={} guest={} type={} sub={} reason={}",
                host, getHostingSession(host), diagnosticPeer(id), static_cast<int>(id.mType),
                static_cast<int>(subId), static_cast<int>(reason));
    origin(id, subId, reason, message, std::move(filteredMessage));
}

LL_TYPE_INSTANCE_HOOK(
    HostLoginHook,
    ll::memory::HookPriority::Normal,
    ServerNetworkHandler,
    &ServerNetworkHandler::$_validateLoginPacket,
    std::optional<PlayerAuthenticationInfo>,
    NetworkIdentifier const& source,
    LoginPacket const&       packet
) {
    // 同一世界的登录共享 AllowList 与 requireNonce，串行处理，避免其他登录读到临时设置。
    static std::mutex loginMutex;
    std::lock_guard lock(loginMutex);
    auto host = gHostingId.load();
    auto& enabled = this->mAllowList.mIsEnabled;
    if (!host || source.mType != NetworkIdentifier::Type::NetherNet) {
        diag::event("validate_passthrough host={} guest={} type={}", host, diagnosticPeer(source), static_cast<int>(source.mType));
        return origin(source, packet);
    }

    auto guest = toP2PId(source.mNetherNetId);
    logger.info(tr("network.host_login", guest.value_or(0)));

    // 对当前发布的世界单独核对一次授权，即使本次登录直接交给游戏处理也能看到结果。
    auto&      serverConfig = this->mNetworkServerConfig.get();
    bool const allowListEnabled = enabled;
    bool const requireNonce = serverConfig.requireNonce;
    auto const joinBehavior = serverConfig.defaultJoinBehavior;
    bool const checkGrant = allowListEnabled || requireNonce;
    auto const world = getHostingSession(host);
    bool const grantMatched = guest && SignalingRouter::getInstance().admitsGuest(host, *guest, world);
    diag::event("validate_begin host={} world={} guest={} matched={} allow_list={} require_nonce={} join_policy={}",
                host, world, guest.value_or(0), grantMatched, allowListEnabled, requireNonce, static_cast<int>(joinBehavior));
    auto validate = [&] {
        if (!checkGrant || !grantMatched) return origin(source, packet);

        struct RestoreLoginPolicy {
            bool& allowListEnabled;
            bool& requireNonce;
            bool  prevAllowList;
            bool  prevRequireNonce;
            ~RestoreLoginPolicy() {
                allowListEnabled = prevAllowList;
                requireNonce     = prevRequireNonce;
            }
        } restore{enabled, serverConfig.requireNonce, allowListEnabled, requireNonce};
        enabled                   = false;
        serverConfig.requireNonce = false;
        return origin(source, packet);
    };
    auto result = validate();
    diag::event("validate_end host={} world={} guest={} auth_info={}", host, world, guest.value_or(0), result.has_value());
    logger.info(tr(
        "network.host_login_result",
        guest.value_or(0),
        tr(grantMatched ? "network.grant_matched" : "network.grant_unmatched"),
        checkGrant,
        allowListEnabled,
        requireNonce,
        magic_enum::enum_name(joinBehavior),
        result.has_value()
    ));
    return result;
}

// 只记录原版处理入口。提交异步任务、进入认证后处理均不等于后续发包成功。
void traceHostStage(std::string_view stage, NetworkIdentifier const& source) {
    auto host = gHostingId.load();
    if (!host || source.mType != NetworkIdentifier::Type::NetherNet) return;
    diag::event("{} host={} world={} guest={}", stage, host, getHostingSession(host), diagnosticPeer(source));
}

LL_TYPE_INSTANCE_HOOK(
    HostAsyncJoinHook, ll::memory::HookPriority::Normal, ServerNetworkHandler,
    &ServerNetworkHandler::_processValidatedLoginPacket, void,
    NetworkIdentifier const& source, std::shared_ptr<LoginPacket> packet,
    PlayerAuthenticationInfo const& info, std::optional<MessToken> const& token
) {
    traceHostStage("join_async_enter", source);
    origin(source, std::move(packet), info, token);
}

LL_TYPE_INSTANCE_HOOK(
    HostAsyncAuthorizedHook, ll::memory::HookPriority::Normal, ServerNetworkHandler,
    &ServerNetworkHandler::$_onClientAsyncAuthorized, void,
    NetworkIdentifier const& source, ConnectionRequest const& request,
    PlayerAuthenticationInfo const& info, std::optional<MessToken> const& token
) {
    traceHostStage("join_async_authorized", source);
    origin(source, request, info, token);
}

LL_TYPE_INSTANCE_HOOK(
    HostAuthenticatedHook, ll::memory::HookPriority::Normal, ServerNetworkHandler,
    &ServerNetworkHandler::_onClientAuthenticated, void,
    NetworkIdentifier const& source, PlayerAuthenticationInfo const& info
) {
    traceHostStage("client_authenticated_enter", source);
    origin(source, info);
}

LL_TYPE_INSTANCE_HOOK(
    HostPacksDownloadedHook, ll::memory::HookPriority::Normal, ServerNetworkHandler,
    &ServerNetworkHandler::engineDownloadingFinishedResponseHelper, void,
    NetworkIdentifier const& source, ResourcePackClientResponsePacket const& packet
) {
    traceHostStage("packs_download_finished", source);
    origin(source, packet);
}

LL_TYPE_INSTANCE_HOOK(
    HostLevelDataHook, ll::memory::HookPriority::Normal, ServerNetworkHandler,
    &ServerNetworkHandler::_sendLevelData, void,
    ServerPlayer& player, NetworkIdentifier const& source
) {
    traceHostStage("level_data_enter", source);
    origin(player, source);
}

using InitializedHandler = void (ServerNetworkHandler::*)(NetworkIdentifier const&, SetLocalPlayerAsInitializedPacket const&);
LL_TYPE_INSTANCE_HOOK(
    HostPlayerInitializedHook, ll::memory::HookPriority::Normal, ServerNetworkHandler,
    static_cast<InitializedHandler>(&ServerNetworkHandler::$handle), void,
    NetworkIdentifier const& source, SetLocalPlayerAsInitializedPacket const& packet
) {
    traceHostStage("player_initialized_received", source);
    origin(source, packet);
}

using NetherNetHookRegistrar = diag::ObservedRegistrar<
    BEDLINK_OBSERVE(CreateTransportHook), BEDLINK_OBSERVE(SetSignalingInterfaceHook),
    BEDLINK_OBSERVE(SetRelayConfigHook), BEDLINK_OBSERVE(ServerHostHook), BEDLINK_OBSERVE(ServerDisconnectHook),
    BEDLINK_OBSERVE(GuestConnectHook), BEDLINK_OBSERVE(GuestResponseHook), BEDLINK_OBSERVE(GuestOpenHook),
    BEDLINK_OBSERVE(GuestConnectionClosedHook), BEDLINK_OBSERVE(IceConnectionStateHook),
    BEDLINK_OBSERVE(HostWorldTickHook), BEDLINK_OBSERVE(HostAnnouncementHook),
    BEDLINK_OBSERVE(HostOpenHook), BEDLINK_OBSERVE(HostLoginReceivedHook),
    BEDLINK_OBSERVE(HostDisconnectRequestedHook), BEDLINK_OBSERVE(HostLoginHook),
    BEDLINK_OBSERVE(HostAsyncJoinHook), BEDLINK_OBSERVE(HostAsyncAuthorizedHook),
    BEDLINK_OBSERVE(HostAuthenticatedHook), BEDLINK_OBSERVE(HostPacksDownloadedHook),
    BEDLINK_OBSERVE(HostLevelDataHook), BEDLINK_OBSERVE(HostPlayerInitializedHook)>;

} // namespace

void enableNetherNetHooks() {
    NetherNetHookRegistrar::hook();
    logger.debug(tr("network.hooks_enabled"));
}

void disableNetherNetHooks() {
    NetherNetHookRegistrar::unhook();
    SignalingRouter::getInstance().reset();
    gHostingId = 0;
    std::lock_guard lock(announcementMutex);
    announcement.reset();
}

void setPublicBroadcast(uint64_t session, bool published) {
    {
        std::lock_guard lock(announcementMutex);
        if (session != hostingSession) return;
        pendingBroadcast = published;
    }
    // 设置页可能暂停世界更新。服务端调度和 onTick 中先拿到处理器的一方负责应用。
    ll::thread::ServerThreadExecutor::getDefault().execute([] {
        if (auto handler = ll::service::getServerNetworkHandler()) applyPendingBroadcast(*handler);
    });
}

void refreshWorldAnnouncement() {
    auto id = getHostingNetworkId();
    if (!id) return;
    if (auto level = ll::service::getLevel()) {
        sampleWorld(*id, *level, ll::service::getServerNetworkHandler().as_ptr());
    }
}

std::optional<WorldAnnouncement> getWorldAnnouncement(uint64_t hostId) {
    std::lock_guard lock(announcementMutex);
    return gHostingId == hostId ? announcement : std::nullopt;
}

uint64_t getHostingSession(uint64_t hostId) {
    std::lock_guard lock(announcementMutex);
    return hostId && gHostingId == hostId ? hostingSession : 0;
}

int getHostingPlayerLimit(uint64_t hostId) {
    std::lock_guard lock(announcementMutex);
    return gHostingId == hostId ? hostingPlayerLimit : 0;
}

std::optional<uint64_t> getHostingNetworkId() {
    if (auto id = gHostingId.load(); id != 0) {
        return id;
    }
    return std::nullopt;
}

} // namespace bedlink::network
