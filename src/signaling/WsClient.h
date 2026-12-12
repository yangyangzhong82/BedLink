#pragma once

#include <memory>
#include <string>

namespace bedlink::signaling {

// Windows 异步 WebSocket。send 可从 NetherNet 回调入队，poll 由客户端线程调用。
class WsClient {
public:
    enum class PollStatus { Active, ConnectTimeout, ServerClosed, ConnectionLost, WriteTimeout };

    explicit WsClient(std::string const& url);
    ~WsClient();

    bool send(std::string message);
    PollStatus poll();
    bool takeSendQueueError();
    bool popReceived(std::string& message);
    bool connected() const;

private:
    struct Impl;
    std::unique_ptr<Impl> mImpl;
};

} // namespace bedlink::signaling
