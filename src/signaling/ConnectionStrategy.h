#pragma once

#include <chrono>
#include <string>
#include <string_view>
#include <vector>

namespace bedlink::signaling {

enum class ConnectionStrategy { Auto, PreferDirect, DirectOnly, PreferRelay, RelayOnly };

inline ConnectionStrategy parseStrategy(std::string_view name) {
    if (name == "preferDirect") return ConnectionStrategy::PreferDirect;
    if (name == "directOnly") return ConnectionStrategy::DirectOnly;
    if (name == "preferRelay") return ConnectionStrategy::PreferRelay;
    if (name == "relayOnly") return ConnectionStrategy::RelayOnly;
    return ConnectionStrategy::Auto;
}

inline bool relayCandidate(std::string_view candidate) {
    auto pos = candidate.find(" typ ");
    if (pos == std::string_view::npos) return false;
    auto type = candidate.substr(pos + 5);
    return type.substr(0, type.find_first_of(" \t\r\n")) == "relay";
}

inline bool keepDirectCandidates(std::string& signal) {
    if (signal.starts_with("CANDIDATEADD ")) return !relayCandidate(signal);
    if (!signal.starts_with("CONNECTREQUEST ") && !signal.starts_with("CONNECTRESPONSE ")) return true;
    size_t pos = 0;
    while ((pos = signal.find("a=candidate:", pos)) != std::string::npos) {
        auto end = signal.find('\n', pos);
        auto count = (end == std::string::npos ? signal.size() : end + 1) - pos;
        if (relayCandidate(std::string_view(signal).substr(pos, count))) signal.erase(pos, count);
        else pos += count;
    }
    return true;
}

// 仅中继诊断模式双向限制 BedLink 信令中的 ICE 候选，包括握手自带的 SDP。
// 保留原始行尾和其他 SDP 属性，不改变原版或其他渠道的连接。
inline bool keepRelayCandidates(std::string& signal) {
    if (signal.starts_with("CANDIDATEADD ")) return relayCandidate(signal);
    if (!signal.starts_with("CONNECTREQUEST ") && !signal.starts_with("CONNECTRESPONSE ")) return true;
    size_t pos = 0;
    while ((pos = signal.find("a=candidate:", pos)) != std::string::npos) {
        auto end = signal.find('\n', pos);
        auto count = (end == std::string::npos ? signal.size() : end + 1) - pos;
        if (relayCandidate(std::string_view(signal).substr(pos, count))) pos += count;
        else signal.erase(pos, count);
    }
    return true;
}

struct CandidateWindow {
    struct Candidate {
        std::string data, messageId;
    };
    std::chrono::steady_clock::time_point until;
    bool                                  delayRelay;
    std::vector<Candidate>                deferred;
};

} // namespace bedlink::signaling
