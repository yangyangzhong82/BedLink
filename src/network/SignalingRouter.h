#pragma once

#include "mc/deps/nether_net/INetherNetTransportInterface.h"
#include "mc/deps/nether_net/ISignalingInterface.h"
#include "mc/deps/nether_net/NetworkID.h"
#include "mc/deps/nether_net/StunRelayServer.h"

#include <chrono>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <unordered_map>
#include <vector>

namespace bedlink::network {

using Transport = NetherNet::INetherNetTransportInterface;
using TransportPtr = std::unique_ptr<Transport, std::function<void(Transport*)>>;
using SignalingPtr = std::shared_ptr<NetherNet::ISignalingInterface>;

class RoutedSignaling;

[[nodiscard]] std::optional<uint64_t> toP2PId(NetherNet::NetworkID const& id);

struct RelayServerStats {
    size_t total           = 0;
    size_t stun            = 0;
    size_t turn            = 0;
    size_t withCredentials = 0;
};

[[nodiscard]] RelayServerStats summarizeRelayServers(std::vector<NetherNet::StunRelayServer> const& servers);
[[nodiscard]] std::vector<NetherNet::StunRelayServer> mergeRelayServers(
    std::vector<NetherNet::StunRelayServer> const& primary,
    std::vector<NetherNet::StunRelayServer> const& fallback
);

struct TransportBinding {
    TransportPtr                                           transport;
    uint64_t                                               localId;
    std::recursive_mutex                                   mutex;
    std::weak_ptr<RoutedSignaling>                         channel;
    bool                                                   applyingRelay = false;
    std::optional<std::vector<NetherNet::StunRelayServer>> nativeRelayConfig;

    SignalingPtr wrap(SignalingPtr const& native);
};

class SignalingRouter {
public:
    using OutboundSink = std::function<bool(uint64_t from, uint64_t to, std::string const& data)>;
    static SignalingRouter& getInstance();

    void setOutboundSink(OutboundSink sink);
    void applyRelayConfig(uint64_t localId, std::vector<NetherNet::StunRelayServer> servers);
    // localId 是本次房间使用的本地 P2P ID。
    void authorizeGuest(uint64_t localId, uint64_t guestId, std::chrono::seconds ttl);
    void revokeGuest(uint64_t localId, uint64_t guestId);
    void setPublishedSession(uint64_t session);
    [[nodiscard]] bool admitsGuest(uint64_t localId, uint64_t guestId, uint64_t session) const;
    using BindGuest = std::function<bool(uint64_t)>;
    void setJoinTarget(uint64_t localId, uint64_t hostId, BindGuest bind);
    bool bindGuestTransport(uint64_t localId, uint64_t hostId, TransportPtr& transport);
    void clearJoinTarget();
    void clearRoutes(bool preserveTransport = false);
    void reset();

    [[nodiscard]] bool hasActiveRoute(uint64_t localId) const;
    [[nodiscard]] bool shouldKeepBedLinkRelay(uint64_t localId) const;
    [[nodiscard]] std::optional<std::vector<NetherNet::StunRelayServer>> getBedLinkRelayConfig(uint64_t localId) const;
    void cacheUnboundNativeRelay(Transport* transport, std::vector<NetherNet::StunRelayServer> const& config);
    [[nodiscard]] bool isBedLinkPeer(uint64_t localId, uint64_t remoteId) const;
    [[nodiscard]] bool isJoiningHost(uint64_t hostId) const;
    bool sendOutbound(uint64_t from, uint64_t to, std::string const& data);
    bool deliver(uint64_t from, uint64_t to, std::string const& data, std::string const& messageId);

    TransportPtr trackTransport(TransportPtr transport, uint64_t localId);
    std::shared_ptr<TransportBinding> findTransport(Transport* transport);
    [[nodiscard]] std::optional<uint64_t> uniqueLocalId();

private:
    using Route = std::pair<uint64_t, uint64_t>;
    std::shared_ptr<TransportBinding> findLocalTransport(uint64_t localId);
    std::vector<std::shared_ptr<TransportBinding>> liveBindings();
    void updateFallback(std::shared_ptr<TransportBinding> const& binding);
    void updateRelayConfig(std::shared_ptr<TransportBinding> const& binding);
    void restoreNativeRelayConfig(std::shared_ptr<TransportBinding> const& binding);

    mutable std::shared_mutex                               mRouteMutex;
    uint64_t                                                mPublishedSession = 0;
    std::map<Route, std::chrono::steady_clock::time_point>   mAuthorizedGuests;
    std::optional<Route>                                    mJoinTarget;
    std::weak_ptr<TransportBinding>                         mJoinTransport;
    BindGuest                                               mBindGuest;
    std::unordered_map<uint64_t, std::vector<NetherNet::StunRelayServer>> mRelayConfigs;
    std::mutex                                              mSinkMutex;
    OutboundSink                                            mOutboundSink;
    std::mutex                                              mBindingMutex;
    std::unordered_map<Transport*, std::weak_ptr<TransportBinding>> mBindings;
    std::unordered_map<Transport*, std::vector<NetherNet::StunRelayServer>> mPendingNativeRelays;
};

class RoutedSignaling final : public NetherNet::ISignalingInterface {
public:
    RoutedSignaling(uint64_t localId, SignalingPtr native);

    Bedrock::Threading::Async<NetherNet::ESessionError>
    SendSignal(NetherNet::NetworkID from, NetherNet::NetworkID to, std::string const& signal) override;
    Bedrock::PubSub::Subscription RegisterEventHandler(NetherNet::ISignalingEventHandler* handler) override;

    bool dispatch(uint64_t from, std::string const& data, std::string const& messageId);
    SignalingPtr const& native() const { return mNative; }

private:
    uint64_t                           mLocalId;
    SignalingPtr                       mNative;
    NetherNet::ISignalingEventHandler* mHandler = nullptr;
};

} // namespace bedlink::network
