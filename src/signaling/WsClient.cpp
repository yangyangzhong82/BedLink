#include "signaling/WsClient.h"

#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Networking.Sockets.h>
#include <winrt/Windows.Storage.Streams.h>

#include <chrono>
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
    bool                    closed = false;
};
} // namespace

struct WsClient::Impl {
    MessageWebSocket         socket;
    std::shared_ptr<Frames>  frames = std::make_shared<Frames>();
    IAsyncAction             connecting{nullptr};
    DataWriter               writer{nullptr};
    DataWriterStoreOperation writing{nullptr};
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
                if (args.MessageType() != SocketMessageType::Utf8 || queue->incoming.size() >= 128) {
                    queue->closed = true;
                    return;
                }
                auto        reader = args.GetDataReader();
                std::string message(reader.UnconsumedBufferLength(), '\0');
                auto*       bytes = reinterpret_cast<uint8_t*>(message.data());
                reader.ReadBytes({bytes, bytes + message.size()});
                queue->incoming.push_back(std::move(message));
            } catch (winrt::hresult_error const&) {
                queue->closed = true;
            }
        });
        socket.Closed([queue = frames](auto const&, auto const&) {
            std::lock_guard lock(queue->mutex);
            queue->closed = true;
        });
        connecting = socket.ConnectAsync(uri);
        deadline   = Clock::now() + std::chrono::seconds(10);
    }

    ~Impl() {
        try {
            socket.Close();
        } catch (winrt::hresult_error const&) {}
    }
};

WsClient::WsClient(std::string const& url) : mImpl(std::make_unique<Impl>(url)) {}
WsClient::~WsClient() = default;

bool WsClient::send(std::string message) {
    auto&           queue = *mImpl->frames;
    std::lock_guard lock(queue.mutex);
    if (queue.closed || queue.outgoing.size() >= 128) return false;
    queue.outgoing.push_back(std::move(message));
    return true;
}

bool WsClient::poll(std::deque<std::string>& received) {
    auto& s = *mImpl;
    if (s.connecting) {
        if (s.connecting.Status() == AsyncStatus::Started) {
            if (Clock::now() >= s.deadline) throw std::runtime_error("WebSocket connect timed out after 10 seconds");
            return true;
        }
        s.connecting.GetResults();
        s.connecting = nullptr;
        s.writer     = DataWriter(s.socket.OutputStream());
        s.isConnected = true;
    }
    auto&       queue = *s.frames;
    std::string next;
    {
        std::lock_guard lock(queue.mutex);
        if (queue.closed) return false;
        received.swap(queue.incoming);
        if (s.writing) {
            if (s.writing.Status() == AsyncStatus::Started) {
                if (Clock::now() >= s.deadline) throw std::runtime_error("WebSocket write timed out after 5 seconds");
                return true;
            }
            s.writing.GetResults();
            s.writing = nullptr;
        }
        if (queue.outgoing.empty()) return true;
        next = std::move(queue.outgoing.front());
        queue.outgoing.pop_front();
    }
    auto* bytes = reinterpret_cast<uint8_t const*>(next.data());
    s.writer.WriteBytes({bytes, bytes + next.size()});
    s.writing  = s.writer.StoreAsync();
    s.deadline = Clock::now() + std::chrono::seconds(5);
    return true;
}

bool WsClient::connected() const { return mImpl->isConnected; }
} // namespace bedlink::signaling
