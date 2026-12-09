#include "network/NetherNetHooks.h"

#include "mod/Global.h"
#include "network/SignalingRouter.h"

#include "ll/api/memory/Hook.h"

#include "mc/deps/nether_net/SimpleNetworkInterfaceImpl.h"
#include "mc/network/ClientNetherNetConnector.h"
#include "mc/network/GameConnectionInfo.h"
#include "mc/network/NetherNetTransportFactory.h"
#include "mc/network/ServerNetherNetConnector.h"

#include <atomic>
#include <utility>

namespace bedlink::network {

namespace {

// 0 表示当前未托管
std::atomic<uint64_t> gHostingId{0};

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
            gHostingId = *id;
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
    if (gHostingId.exchange(0) != 0) {
        logger.info(tr("network.host_stopped"));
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
    CreateTransportHook, SetSignalingInterfaceHook, ServerHostHook, ServerDisconnectHook, GuestConnectHook>;

} // namespace

void enableNetherNetHooks() {
    NetherNetHookRegistrar::hook();
    logger.debug(tr("network.hooks_enabled"));
}

void disableNetherNetHooks() {
    NetherNetHookRegistrar::unhook();
    SignalingRouter::getInstance().reset();
    gHostingId = 0;
}

std::optional<uint64_t> getHostingNetworkId() {
    if (auto id = gHostingId.load(); id != 0) {
        return id;
    }
    return std::nullopt;
}

} // namespace bedlink::network
