#include "network/SignalingRouter.h"

#include "mod/Global.h"
#include "network/AsyncUtil.h"

#include "mc/deps/core/utility/pub_sub/Subscription.h"
#include "mc/deps/nether_net/ISignalingEventHandler.h"
#include "mc/deps/nether_net/signaling/MessageReceived.h"

#include <algorithm>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

// 客户端内联了这些默认构造函数。按 LL 头文件构造真实成员。
Bedrock::PubSub::Subscription::Subscription() = default;
NetherNet::NetworkID::NetworkID() = default;
NetherNet::SignalingEvents::MessageReceived::MessageReceived() = default;

namespace bedlink::network {

namespace {
std::string_view signalKind(std::string_view data) {
    if (data.starts_with("CONNECTREQUEST ")) return "CONNECTREQUEST";
    if (data.starts_with("CONNECTRESPONSE ")) return "CONNECTRESPONSE";
    if (data.starts_with("CANDIDATEADD ")) return "CANDIDATEADD";
    if (data.starts_with("CONNECTERROR ")) return "CONNECTERROR";
    return "?";
}
} // namespace

std::optional<uint64_t> toP2PId(NetherNet::NetworkID const& id) {
    if (auto const* p2p = std::get_if<NetherNet::P2P::NetworkID>(&id)) {
        return p2p->mValue;
    }
    return std::nullopt;
}

RoutedSignaling::RoutedSignaling(uint64_t localId, SignalingPtr native)
: mLocalId(localId), mNative(std::move(native)) {}

Bedrock::Threading::Async<NetherNet::ESessionError>
RoutedSignaling::SendSignal(NetherNet::NetworkID from, NetherNet::NetworkID to, std::string const& signal) {
    auto& router = SignalingRouter::getInstance();
    auto  toId   = toP2PId(to);
    if (toId && toP2PId(from) == mLocalId && router.isBedLinkPeer(mLocalId, *toId)) {
        return makeReadyAsync(
            router.sendOutbound(mLocalId, *toId, signal) ? NetherNet::ESessionError::ESessionErrorNone
                                                        : NetherNet::ESessionError::ESessionErrorSignalingFailedToSend
        );
    }
    if (mNative) {
        return mNative->SendSignal(std::move(from), std::move(to), signal);
    }
    return makeReadyAsync(NetherNet::ESessionError::ESessionErrorNoSignalingChannel);
}

Bedrock::PubSub::Subscription RoutedSignaling::RegisterEventHandler(NetherNet::ISignalingEventHandler* handler) {
    mHandler = handler;
    if (mNative) {
        return mNative->RegisterEventHandler(handler);
    }
    return {};
}

bool RoutedSignaling::dispatch(uint64_t from, std::string const& data, std::string const& messageId) {
    if (!mHandler) {
        return false;
    }
    NetherNet::SignalingEvents::MessageReceived event;
    event.mFrom->emplace<NetherNet::P2P::NetworkID>(NetherNet::P2P::NetworkID{from});
    event.mMessage   = data;
    event.mMessageId = messageId;
    mHandler->OnSignalingEvent(event);
    return true;
}

SignalingPtr TransportBinding::wrap(SignalingPtr const& native) {
    // updateFallback 已登记自己的通道，不再套一层路由。
    if (native && native == channel.lock()) {
        return native;
    }
    // 原版可能在建连时清空信令接口，已授权的房间仍需要收发首轮信令。
    if (!native && !SignalingRouter::getInstance().hasActiveRoute(localId)) {
        channel.reset();
        return {};
    }
    auto wrapped = std::make_shared<RoutedSignaling>(localId, native);
    channel      = wrapped;
    return wrapped;
}

SignalingRouter& SignalingRouter::getInstance() {
    static SignalingRouter instance;
    return instance;
}

void SignalingRouter::setOutboundSink(OutboundSink sink) {
    std::lock_guard lock(mSinkMutex);
    mOutboundSink = std::move(sink);
}

void SignalingRouter::applyRelayConfig(uint64_t localId, std::vector<NetherNet::StunRelayServer> servers) {
    {
        std::unique_lock lock(mRouteMutex);
        mRelayConfigs[localId] = std::move(servers);
    }
    for (auto const& binding : liveBindings()) {
        if (binding->localId == localId) updateRelayConfig(binding);
    }
}

void SignalingRouter::updateRelayConfig(std::shared_ptr<TransportBinding> const& binding) {
    if (!binding) return;
    std::lock_guard lock(binding->mutex);
    std::vector<NetherNet::StunRelayServer> servers;
    {
        std::shared_lock routes(mRouteMutex);
        auto it = mRelayConfigs.find(binding->localId);
        if (it == mRelayConfigs.end()) return;
        servers = it->second;
    }
    binding->transport->SetRelayConfig(servers);
}

void SignalingRouter::setPublishedSession(uint64_t session) {
    std::unique_lock lock(mRouteMutex);
    mPublishedSession = session;
}

bool SignalingRouter::admitsGuest(uint64_t localId, uint64_t guestId, uint64_t session) const {
    std::shared_lock lock(mRouteMutex);
    if (!session || session != mPublishedSession) return false;
    auto it = mAuthorizedGuests.find({localId, guestId});
    return it != mAuthorizedGuests.end() && it->second > std::chrono::steady_clock::now();
}

void SignalingRouter::authorizeGuest(uint64_t localId, uint64_t guestId, std::chrono::seconds ttl) {
    {
        std::unique_lock lock(mRouteMutex);
        mAuthorizedGuests[{localId, guestId}] = std::chrono::steady_clock::now() + ttl;
    }
    updateFallback(findLocalTransport(localId));
}

void SignalingRouter::revokeGuest(uint64_t localId, uint64_t guestId) {
    {
        std::unique_lock lock(mRouteMutex);
        mAuthorizedGuests.erase({localId, guestId});
    }
    updateFallback(findLocalTransport(localId));
}

void SignalingRouter::setJoinTarget(uint64_t localId, uint64_t hostId, BindGuest bind) {
    std::shared_ptr<TransportBinding> previous;
    {
        std::unique_lock lock(mRouteMutex);
        previous = mJoinTransport.lock();
        mJoinTransport.reset();
        mJoinTarget = Route{localId, hostId};
        mBindGuest = std::move(bind);
    }
    if (previous && previous->localId != localId) updateFallback(previous);
}

bool SignalingRouter::bindGuestTransport(uint64_t localId, uint64_t hostId, TransportPtr& transport) {
    uint64_t previous;
    {
        std::unique_lock lock(mRouteMutex);
        if (!mJoinTarget || mJoinTarget->second != hostId) return true;
        if (!transport) {
            logger.warn(tr("network.guest_no_transport", localId));
            return false;
        }
        previous = mJoinTarget->first;
        // 同一 WebSocket 上，先排队更新授权，再允许原版发出首条信令。
        if (previous != localId && !mBindGuest(localId)) return false;
        // 入房批准时可能还没有实际 Transport，将中继配置随客机 ID 一起迁移。
        if (previous != localId) {
            auto relay = mRelayConfigs.extract(previous);
            if (!relay.empty()) {
                relay.key() = localId;
                mRelayConfigs.erase(localId);
                mRelayConfigs.insert(std::move(relay));
            }
        }
        mJoinTarget->first = localId;
    }
    if (previous != localId) updateFallback(findLocalTransport(previous));
    auto binding = findTransport(transport.get());
    if (binding) {
        updateRelayConfig(binding);
        updateFallback(binding);
    } else {
        // 客机传输可能在工厂 Hook 启用前就已创建，补登记并保留原版释放器。
        transport = trackTransport(std::move(transport), localId);
        binding = findTransport(transport.get());
    }
    {
        std::unique_lock lock(mRouteMutex);
        if (mJoinTarget != Route{localId, hostId}) return false;
        // 同一 P2P ID 可能有多个传输，只有发起 connect 的实例持有本次 WebRTC 会话。
        mJoinTransport = binding;
    }
    logger.info(tr("network.guest_transport_ready", localId, hostId, previous));
    return true;
}

void SignalingRouter::clearJoinTarget() {
    std::shared_ptr<TransportBinding> previous;
    {
        std::unique_lock lock(mRouteMutex);
        previous = mJoinTransport.lock();
        mJoinTransport.reset();
        if (mJoinTarget) mRelayConfigs.erase(mJoinTarget->first);
        mJoinTarget.reset();
        mBindGuest = {};
    }
    updateFallback(previous);
}

void SignalingRouter::clearRoutes() {
    {
        std::unique_lock lock(mRouteMutex);
        mPublishedSession = 0;
        mAuthorizedGuests.clear();
        mJoinTarget.reset();
        mJoinTransport.reset();
        mBindGuest = {};
        mRelayConfigs.clear();
    }
    for (auto& binding : liveBindings()) {
        updateFallback(binding);
    }
}

bool SignalingRouter::isBedLinkPeer(uint64_t localId, uint64_t remoteId) const {
    Route            route{localId, remoteId};
    std::shared_lock lock(mRouteMutex);
    auto             it = mAuthorizedGuests.find(route);
    return mJoinTarget == route || (it != mAuthorizedGuests.end() && it->second > std::chrono::steady_clock::now());
}

bool SignalingRouter::isJoiningHost(uint64_t hostId) const {
    std::shared_lock lock(mRouteMutex);
    return mJoinTarget && mJoinTarget->second == hostId;
}

bool SignalingRouter::sendOutbound(uint64_t from, uint64_t to, std::string const& data) {
    OutboundSink sink;
    {
        std::lock_guard lock(mSinkMutex);
        sink = mOutboundSink;
    }
    if (!sink || !sink(from, to, data)) {
        logger.warn(tr("network.signal_out_failed", from, to));
        return false;
    }
    logger.info(tr("network.signal_out", from, to, data.size(), signalKind(data)));
    return true;
}

bool SignalingRouter::deliver(uint64_t from, uint64_t to, std::string const& data, std::string const& messageId) {
    std::shared_ptr<TransportBinding> binding;
    {
        std::shared_lock lock(mRouteMutex);
        if (mJoinTarget == Route{to, from}) {
            binding = mJoinTransport.lock();
        } else {
            auto it = mAuthorizedGuests.find({to, from});
            if (it == mAuthorizedGuests.end() || it->second <= std::chrono::steady_clock::now()) return false;
            lock.unlock();
            binding = findLocalTransport(to);
        }
    }
    if (!binding) {
        logger.warn(tr("network.signal_in_no_transport", to));
        return false;
    }
    // binding 保持原版句柄存活，直到处理器返回。
    std::lock_guard lock(binding->mutex);
    auto channel = binding->channel.lock();
    if (!channel || !channel->dispatch(from, data, messageId)) {
        logger.warn(tr("network.signal_in_no_handler", from, to));
        return false;
    }
    logger.info(tr("network.signal_in", from, to, data.size(), signalKind(data)));
    return true;
}

TransportPtr SignalingRouter::trackTransport(TransportPtr transport, uint64_t localId) {
    auto* raw = transport.get();
    std::shared_ptr<TransportBinding> binding;
    {
        std::lock_guard lock(mBindingMutex);
        std::erase_if(mBindings, [](auto const& entry) { return entry.second.expired(); });
        auto& slot = mBindings[raw];
        binding = slot.lock();
        if (!binding) {
            binding = std::make_shared<TransportBinding>();
            binding->localId   = localId;
            binding->transport = std::move(transport);
            slot = binding;
        }
    }
    // 绑定保留第一个原版句柄。复用同一指针时，每个额外句柄仍各自释放一次。
    std::function<void(Transport*)> release = transport ? transport.get_deleter() : nullptr;
    TransportPtr handle(raw, [binding, release = std::move(release)](Transport* p) mutable {
        if (release) {
            release(p);
        }
        binding.reset();
    });
    transport.release();
    updateRelayConfig(binding);
    updateFallback(binding);
    return handle;
}

std::shared_ptr<TransportBinding> SignalingRouter::findTransport(Transport* transport) {
    std::lock_guard lock(mBindingMutex);
    auto it = mBindings.find(transport);
    return it == mBindings.end() ? nullptr : it->second.lock();
}

std::shared_ptr<TransportBinding> SignalingRouter::findLocalTransport(uint64_t localId) {
    std::lock_guard lock(mBindingMutex);
    for (auto const& [_, weak] : mBindings) {
        if (auto binding = weak.lock(); binding && binding->localId == localId) {
            return binding;
        }
    }
    return {};
}

std::vector<std::shared_ptr<TransportBinding>> SignalingRouter::liveBindings() {
    std::vector<std::shared_ptr<TransportBinding>> result;
    std::lock_guard lock(mBindingMutex);
    for (auto const& [_, weak] : mBindings) {
        if (auto binding = weak.lock()) {
            result.push_back(std::move(binding));
        }
    }
    return result;
}

std::optional<uint64_t> SignalingRouter::uniqueLocalId() {
    std::optional<uint64_t> id;
    for (auto const& binding : liveBindings()) {
        if (id && *id != binding->localId) return std::nullopt;
        id = binding->localId;
    }
    return id;
}

bool SignalingRouter::hasActiveRoute(uint64_t localId) const {
    std::shared_lock routes(mRouteMutex);
    auto now = std::chrono::steady_clock::now();
    return (mJoinTarget && mJoinTarget->first == localId)
        || std::ranges::any_of(mAuthorizedGuests, [&](auto const& guest) {
               return guest.first.first == localId && guest.second > now;
           });
}

void SignalingRouter::updateFallback(std::shared_ptr<TransportBinding> const& binding) {
    if (!binding) {
        return;
    }
    std::lock_guard lock(binding->mutex);
    auto current = binding->channel.lock();
    if (current && current->native()) return;
    bool active = hasActiveRoute(binding->localId);
    if (active && !current) {
        auto fallback = std::make_shared<RoutedSignaling>(binding->localId, nullptr);
        binding->channel = fallback;
        binding->transport->SetSignalingInterface(fallback);
    } else if (!active && current) {
        binding->transport->SetSignalingInterface(nullptr);
        binding->channel.reset();
    }
}

void SignalingRouter::reset() {
    // Hook 已移除，直接把每个存活的 Transport 交还给原生信令。
    {
        std::unique_lock lock(mRouteMutex);
        mAuthorizedGuests.clear();
        mJoinTarget.reset();
        mJoinTransport.reset();
        mBindGuest = {};
        mRelayConfigs.clear();
    }
    setOutboundSink({});
    for (auto& binding : liveBindings()) {
        std::lock_guard lock(binding->mutex);
        if (auto current = binding->channel.lock()) {
            binding->transport->SetSignalingInterface(current->native());
            binding->channel.reset();
        }
    }
    std::lock_guard lock(mBindingMutex);
    mBindings.clear();
}

} // namespace bedlink::network
