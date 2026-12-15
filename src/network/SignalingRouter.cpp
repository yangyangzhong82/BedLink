#include "network/SignalingRouter.h"

#include "mod/Global.h"
#include "mod/JoinDiagnostics.h"
#include "network/AsyncUtil.h"

#include "mc/deps/core/utility/pub_sub/Subscription.h"
#include "mc/deps/nether_net/ISignalingEventHandler.h"
#include "mc/deps/nether_net/signaling/MessageReceived.h"

#include <algorithm>
#include <cctype>
#include <string>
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
bool startsWithIgnoreCase(std::string_view value, std::string_view prefix) {
    if (value.size() < prefix.size()) return false;
    for (size_t i = 0; i < prefix.size(); ++i) {
        auto a = static_cast<unsigned char>(value[i]);
        auto b = static_cast<unsigned char>(prefix[i]);
        if (std::tolower(a) != std::tolower(b)) return false;
    }
    return true;
}

std::string_view extractCandidateType(std::string_view line) {
    constexpr std::string_view marker = " typ ";
    auto pos = line.find(marker);
    if (pos == std::string_view::npos) return {};
    auto rest = line.substr(pos + marker.size());
    auto end  = rest.find_first_of(" \t\r\n");
    return rest.substr(0, end);
}

std::string summarizeSdpCandidates(std::string_view kind, std::string_view data) {
    size_t host = 0, srflx = 0, prflx = 0, relay = 0, other = 0;
    size_t pos = 0;
    while (pos < data.size()) {
        auto next = data.find('\n', pos);
        auto line = data.substr(pos, next == std::string_view::npos ? std::string_view::npos : next - pos);
        if (line.find("a=candidate:") != std::string_view::npos) {
            auto typ = extractCandidateType(line);
            if (typ == "host") ++host;
            else if (typ == "srflx") ++srflx;
            else if (typ == "prflx") ++prflx;
            else if (typ == "relay") ++relay;
            else ++other;
        }
        if (next == std::string_view::npos) break;
        pos = next + 1;
    }
    if (host + srflx + prflx + relay + other == 0) return std::string(kind);
    std::string out(kind);
    out += ", sdp=h" + std::to_string(host);
    out += "/s" + std::to_string(srflx);
    out += "/p" + std::to_string(prflx);
    out += "/r" + std::to_string(relay);
    if (other > 0) out += "/o" + std::to_string(other);
    return out;
}

std::string signalSummary(std::string_view data) {
    if (data.starts_with("CONNECTREQUEST ")) return summarizeSdpCandidates("CONNECTREQUEST", data);
    if (data.starts_with("CONNECTRESPONSE ")) return summarizeSdpCandidates("CONNECTRESPONSE", data);
    if (data.starts_with("CANDIDATEADD ")) {
        if (auto typ = extractCandidateType(data); !typ.empty()) {
            std::string out("CANDIDATEADD, typ=");
            out.append(typ);
            return out;
        }
        return "CANDIDATEADD";
    }
    if (data.starts_with("CONNECTERROR ")) return "CONNECTERROR";
    return "?";
}
} // namespace

RelayServerStats summarizeRelayServers(std::vector<NetherNet::StunRelayServer> const& servers) {
    RelayServerStats stats;
    stats.total = servers.size();
    for (auto const& server : servers) {
        if (startsWithIgnoreCase(server.mUri, "turn:") || startsWithIgnoreCase(server.mUri, "turns:")) {
            ++stats.turn;
        } else if (startsWithIgnoreCase(server.mUri, "stun:") || startsWithIgnoreCase(server.mUri, "stuns:")) {
            ++stats.stun;
        }
        if (!server.mUsername.empty() && !server.mPassword.empty()) {
            ++stats.withCredentials;
        }
    }
    return stats;
}

std::vector<NetherNet::StunRelayServer> mergeRelayServers(
    std::vector<NetherNet::StunRelayServer> const& primary,
    std::vector<NetherNet::StunRelayServer> const& fallback
) {
    std::vector<NetherNet::StunRelayServer> merged;
    merged.reserve(primary.size() + fallback.size());
    auto appendUnique = [&](std::vector<NetherNet::StunRelayServer> const& list) {
        for (auto const& server : list) {
            if (server.mUri.empty()) continue;
            bool exists = std::ranges::any_of(merged, [&](auto const& existing) {
                return existing.mUri == server.mUri && existing.mUsername == server.mUsername
                    && existing.mPassword == server.mPassword;
            });
            if (!exists) {
                merged.push_back(server);
            }
        }
    };
    appendUnique(primary);
    appendUnique(fallback);
    return merged;
}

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
    auto stats = summarizeRelayServers(servers);
    {
        std::unique_lock lock(mRouteMutex);
        mRelayConfigs[localId] = std::move(servers);
    }
    bool applied = false;
    for (auto const& binding : liveBindings()) {
        if (binding->localId == localId) {
            updateRelayConfig(binding);
            applied = true;
        }
    }
    if (!applied) {
        logger.info(tr(
            "network.relay_queued",
            localId,
            stats.total,
            stats.stun,
            stats.turn,
            stats.withCredentials
        ));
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
    // 合并保留原版 Microsoft/PlayFab TURN 配置，避免无自建 TURN 的大厅用纯 STUN 覆盖掉原版中继。
    size_t nativeCount = binding->nativeRelayConfig ? binding->nativeRelayConfig->size() : 0;
    auto   merged      = binding->nativeRelayConfig ? mergeRelayServers(servers, *binding->nativeRelayConfig)
                                                    : mergeRelayServers(servers, {});
    if (merged.empty()) return;
    struct ResetApplying {
        bool& flag;
        ~ResetApplying() { flag = false; }
    } guard{binding->applyingRelay};
    binding->applyingRelay = true;
    binding->transport->SetRelayConfig(merged);
    auto stats = summarizeRelayServers(merged);
    logger.info(tr(
        "network.relay_applied",
        binding->localId,
        stats.total,
        stats.stun,
        stats.turn,
        stats.withCredentials,
        nativeCount
    ));
}

void SignalingRouter::restoreNativeRelayConfig(std::shared_ptr<TransportBinding> const& binding) {
    if (!binding) return;
    std::lock_guard lock(binding->mutex);
    if (!binding->nativeRelayConfig || shouldKeepBedLinkRelay(binding->localId)) return;
    auto servers = *binding->nativeRelayConfig;
    struct ResetApplying {
        bool& flag;
        ~ResetApplying() { flag = false; }
    } guard{binding->applyingRelay};
    binding->applyingRelay = true;
    binding->transport->SetRelayConfig(servers);
    auto stats = summarizeRelayServers(servers);
    logger.debug(tr(
        "network.relay_restored",
        binding->localId,
        stats.total,
        stats.stun,
        stats.turn,
        stats.withCredentials
    ));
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
    diag::event("guest_transport old={} new={} host={}", previous, localId, hostId);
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
    restoreNativeRelayConfig(previous);
    updateFallback(previous);
}

void SignalingRouter::clearRoutes(bool preserveTransport) {
    {
        std::unique_lock lock(mRouteMutex);
        mPublishedSession = 0;
        mAuthorizedGuests.clear();
        mJoinTarget.reset();
        mJoinTransport.reset();
        mBindGuest = {};
        mRelayConfigs.clear();
    }
    // 大厅掉线时立即撤销授权，已建立的游戏连接沿用当前传输配置。
    if (preserveTransport) return;
    for (auto& binding : liveBindings()) {
        restoreNativeRelayConfig(binding);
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
    bool queued = sink && sink(from, to, data);
    diag::event("signal_out from={} to={} bytes={} queued={}", from, to, data.size(), queued);
    if (!queued) {
        logger.warn(tr("network.signal_out_failed", from, to));
        return false;
    }
    logger.info(tr("network.signal_out", from, to, data.size(), signalSummary(data)));
    return true;
}

bool SignalingRouter::deliver(uint64_t from, uint64_t to, std::string const& data, std::string const& messageId) {
    diag::event("signal_in from={} to={} bytes={}", from, to, data.size());
    std::shared_ptr<TransportBinding> binding;
    {
        std::shared_lock lock(mRouteMutex);
        if (mJoinTarget == Route{to, from}) {
            binding = mJoinTransport.lock();
        } else {
            auto it = mAuthorizedGuests.find({to, from});
            if (it == mAuthorizedGuests.end() || it->second <= std::chrono::steady_clock::now()) {
                diag::event("signal_drop from={} to={} cause=no_active_route", from, to);
                return false;
            }
            lock.unlock();
            binding = findLocalTransport(to);
        }
    }
    if (!binding) {
        diag::event("signal_drop from={} to={} cause=no_transport", from, to);
        logger.warn(tr("network.signal_in_no_transport", to));
        return false;
    }
    // binding 保持原版句柄存活，直到处理器返回。
    std::lock_guard lock(binding->mutex);
    auto channel = binding->channel.lock();
    if (!channel || !channel->dispatch(from, data, messageId)) {
        diag::event("signal_drop from={} to={} cause=no_handler", from, to);
        logger.warn(tr("network.signal_in_no_handler", from, to));
        return false;
    }
    diag::event("signal_dispatched from={} to={} bytes={}", from, to, data.size());
    logger.info(tr("network.signal_in", from, to, data.size(), signalSummary(data)));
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
            if (auto pending = mPendingNativeRelays.find(raw); pending != mPendingNativeRelays.end()) {
                binding->nativeRelayConfig = std::move(pending->second);
                mPendingNativeRelays.erase(pending);
            }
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

bool SignalingRouter::shouldKeepBedLinkRelay(uint64_t localId) const {
    std::shared_lock routes(mRouteMutex);
    auto it = mRelayConfigs.find(localId);
    return it != mRelayConfigs.end() && !it->second.empty();
}

std::optional<std::vector<NetherNet::StunRelayServer>> SignalingRouter::getBedLinkRelayConfig(uint64_t localId) const {
    std::shared_lock routes(mRouteMutex);
    auto it = mRelayConfigs.find(localId);
    if (it == mRelayConfigs.end() || it->second.empty()) return std::nullopt;
    return it->second;
}

void SignalingRouter::cacheUnboundNativeRelay(
    Transport*                                     transport,
    std::vector<NetherNet::StunRelayServer> const& config
) {
    if (!transport || config.empty()) return;
    std::lock_guard lock(mBindingMutex);
    mPendingNativeRelays[transport] = config;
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
        if (binding->nativeRelayConfig) {
            binding->transport->SetRelayConfig(*binding->nativeRelayConfig);
            binding->nativeRelayConfig.reset();
        }
        if (auto current = binding->channel.lock()) {
            binding->transport->SetSignalingInterface(current->native());
            binding->channel.reset();
        }
    }
    std::lock_guard lock(mBindingMutex);
    mBindings.clear();
    mPendingNativeRelays.clear();
}

} // namespace bedlink::network
