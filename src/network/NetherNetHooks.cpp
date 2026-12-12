#include "network/NetherNetHooks.h"

#include "mod/Global.h"
#include "network/SignalingRouter.h"

#include "ll/api/memory/Hook.h"
#include "ll/api/service/Bedrock.h"

#include "mc/deps/nether_net/SimpleNetworkInterfaceImpl.h"
#include "mc/network/ClientNetherNetConnector.h"
#include "mc/network/ConnectionDefinition.h"
#include "mc/network/GameConnectionInfo.h"
#include "mc/network/NetherNetTransportFactory.h"
#include "mc/network/ServerNetworkHandler.h"
#include "mc/network/NetworkIdentifier.h"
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

LL_TYPE_INSTANCE_HOOK(
    ServerHostHook,
    ll::memory::HookPriority::Normal,
    ServerNetherNetConnector,
    &ServerNetherNetConnector::$host,
    bool,
    ConnectionDefinition const& definition,
    PrivateKeyManager const&    keys
) {
    bool ok = origin(definition, keys);
    if (ok) {
        if (auto id = toP2PId(this->mNetworkID.get())) {
            {
                std::lock_guard lock(announcementMutex);
                announcement.reset();
                hostingPlayerLimit = definition.maxNumPlayers;
                ++hostingSession;
                gHostingId = *id;
            }
            logger.info(tr("network.host_started", *id));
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
    auto host  = toP2PId(primary.mNetherNetId.get());
    auto local = toP2PId(this->mNetworkID.get());
    if (host && local && !SignalingRouter::getInstance().bindGuestTransport(*local, *host)) return false;
    return origin(primary, backup, std::move(identity));
}

using NetherNetHookRegistrar = ll::memory::HookRegistrar<
    CreateTransportHook, SetSignalingInterfaceHook, ServerHostHook, ServerDisconnectHook, GuestConnectHook, HostWorldTickHook,
    HostAnnouncementHook>;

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
