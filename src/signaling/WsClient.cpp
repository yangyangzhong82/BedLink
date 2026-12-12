#include "signaling/WsClient.h"

#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Networking.Sockets.h>
#include <winrt/Windows.Storage.Streams.h>

#include <chrono>
#include <deque>
#include <mutex>
#include <stdexcept>

namespace bedlink::signaling {
namespace {
using namespace winrt::Windows::Foundation;
using namespace winrt::Windows::Networking::Sockets;
using namespace winrt::Windows::Storage::Streams;
using Clock = std::chrono::steady_clock;

struct Frames {
    std::mutex              mutex;
    std::deque<std::string> incoming;
    std::deque<std::string> outgoing;
    size_t                  incomingBytes = 0;
    DataWriter              writer{nullptr};
    bool                    writing = false;
    Clock::time_point       writeDeadline;
    bool                    closed = false;
    bool                    serverClosed = false;
    bool                    sendQueueFull = false;

    // 持锁领取唯一的写任务。归还任务和检查空队列在同一把锁内完成。
    bool startWrite() {
        if (closed || !writer || writing || outgoing.empty()) return false;
        writing = true;
        writeDeadline = Clock::now() + std::chrono::seconds(5);
        return true;
    }

    static winrt::fire_and_forget drain(std::shared_ptr<Frames> queue) {
        try {
            co_await winrt::resume_background();
            for (;;) {
                std::string message;
                {
                    std::lock_guard lock(queue->mutex);
                    if (queue->closed || queue->outgoing.empty()) {
                        queue->writing = false;
                        co_return;
                    }
                    message = std::move(queue->outgoing.front());
                    queue->outgoing.pop_front();
                    queue->writeDeadline = Clock::now() + std::chrono::seconds(5);
                }
                auto* bytes = reinterpret_cast<uint8_t const*>(message.data());
                queue->writer.WriteBytes({bytes, bytes + message.size()});
                co_await queue->writer.StoreAsync();
            }
        } catch (winrt::hresult_error const&) {
            std::lock_guard lock(queue->mutex);
            queue->closed = true;
        }
    }
};
} // namespace

struct WsClient::Impl {
    MessageWebSocket         socket;
    std::shared_ptr<Frames>  frames = std::make_shared<Frames>();
    IAsyncAction             connecting{nullptr};
    Clock::time_point        deadline;
    bool                     isConnected = false;

    explicit Impl(std::string const& url) {
        Uri uri(winrt::to_hstring(url));
        if (uri.SchemeName() != L"ws" && uri.SchemeName() != L"wss") {
            throw std::invalid_argument("Expected ws:// or wss://");
        }
        socket.Control().MessageType(SocketMessageType::Utf8);
        socket.Control().MaxMessageSize(1024 * 1024);
        socket.MessageReceived([queue = frames](auto const&, MessageWebSocketMessageReceivedEventArgs const& args) {
            std::lock_guard lock(queue->mutex);
            try {
                if (args.MessageType() != SocketMessageType::Utf8 || queue->incoming.size() >= 512) {
                    queue->closed = true;
                    return;
                }
                auto        reader = args.GetDataReader();
                auto size = reader.UnconsumedBufferLength();
                if (queue->incomingBytes + size > 128 * 1024 * 1024) {
                    queue->closed = true;
                    return;
                }
                std::string message(size, '\0');
                auto*       bytes = reinterpret_cast<uint8_t*>(message.data());
                reader.ReadBytes({bytes, bytes + message.size()});
                queue->incoming.push_back(std::move(message));
                queue->incomingBytes += size;
            } catch (winrt::hresult_error const&) {
                queue->closed = true;
            }
        });
        socket.Closed([queue = frames](auto const&, WebSocketClosedEventArgs const& args) {
            std::lock_guard lock(queue->mutex);
            if (queue->closed) return;
            auto code = args.Code();
            // 正常关闭、服务离开和服务重启。
            queue->serverClosed = code == 1000 || code == 1001 || code == 1012;
            queue->closed = true;
        });
        connecting = socket.ConnectAsync(uri);
        deadline   = Clock::now() + std::chrono::seconds(10);
    }

    ~Impl() {
        {
            std::lock_guard lock(frames->mutex);
            frames->closed = true;
        }
        try {
            socket.Close();
        } catch (winrt::hresult_error const&) {}
    }
};

WsClient::WsClient(std::string const& url) : mImpl(std::make_unique<Impl>(url)) {}
WsClient::~WsClient() = default;

bool WsClient::send(std::string message) {
    auto queue = mImpl->frames;
    {
        std::lock_guard lock(queue->mutex);
        if (queue->closed) return false;
        if (queue->outgoing.size() >= 128) {
            queue->sendQueueFull = true;
            return false;
        }
        queue->outgoing.push_back(std::move(message));
        if (!queue->startWrite()) return true;
    }
    Frames::drain(std::move(queue));
    return true;
}

WsClient::PollStatus WsClient::poll() {
    auto& s = *mImpl;
    if (s.connecting) {
        if (s.connecting.Status() == AsyncStatus::Started) {
            if (Clock::now() >= s.deadline) return PollStatus::ConnectTimeout;
            return PollStatus::Active;
        }
        s.connecting.GetResults();
        s.connecting = nullptr;
        s.isConnected = true;
        bool start;
        {
            std::lock_guard lock(s.frames->mutex);
            s.frames->writer = DataWriter(s.socket.OutputStream());
            start = s.frames->startWrite();
        }
        if (start) Frames::drain(s.frames);
    }
    std::lock_guard lock(s.frames->mutex);
    if (s.frames->closed) return s.frames->serverClosed ? PollStatus::ServerClosed : PollStatus::ConnectionLost;
    if (s.frames->writing && Clock::now() >= s.frames->writeDeadline) return PollStatus::WriteTimeout;
    return PollStatus::Active;
}

bool WsClient::takeSendQueueError() {
    auto& frames = *mImpl->frames;
    std::lock_guard lock(frames.mutex);
    bool full = frames.sendQueueFull;
    frames.sendQueueFull = false;
    return full;
}

bool WsClient::popReceived(std::string& message) {
    auto& frames = *mImpl->frames;
    std::lock_guard lock(frames.mutex);
    if (frames.closed || frames.incoming.empty()) return false;
    frames.incomingBytes -= frames.incoming.front().size();
    message = std::move(frames.incoming.front());
    frames.incoming.pop_front();
    return true;
}

bool WsClient::connected() const { return mImpl->isConnected; }
} // namespace bedlink::signaling
