#pragma once

#include <atomic>
#include <cstdint>
#include <fmt/format.h>
#include <string_view>

namespace bedlink::diag {

// 当前大厅加入尝试的编号，仅用于关联日志。
inline std::atomic<uint64_t> guestAttempt{0};

void start() noexcept;
void stop() noexcept;
void write(std::string_view line) noexcept;

template <typename... Args>
void event(fmt::format_string<Args...> format, Args&&... args) noexcept {
    try {
        write(fmt::format(format, std::forward<Args>(args)...));
    } catch (...) {
        // 诊断失败不能打断游戏回调。
    }
}

} // namespace bedlink::diag
