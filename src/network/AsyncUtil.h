#pragma once

#include "mc/deps/core/threading/Async.h"
#include "mc/deps/core/threading/AsyncStatus.h"
#include "mc/deps/core/threading/IAsyncResult.h"

#include <memory>
#include <system_error>
#include <utility>

namespace bedlink::network {

// 已完成态的 IAsyncResult，用于在 Hook 中直接向游戏返回结果。
template <typename T>
class ReadyAsyncResult final : public Bedrock::Threading::IAsyncResult<T> {
public:
    explicit ReadyAsyncResult(T value) : mValue(std::move(value)) {}

    Bedrock::Threading::AsyncBase::DiagnosticInfo getAsyncDiagnosticInfo() const override { return {}; }

    Bedrock::Threading::AsyncStatus getStatus() const override { return Bedrock::Threading::AsyncStatus::Completed; }

    std::error_code getError() const override { return {}; }

    void cancel() override {}

    T getResult() const override { return mValue; }

    void addOnComplete(typename Bedrock::Threading::IAsyncResult<T>::CompletionHandler handler) override {
        if (handler) {
            handler(*this);
        }
    }

private:
    T mValue;
};

template <typename T>
[[nodiscard]] Bedrock::Threading::Async<T> makeReadyAsync(T value) {
    return Bedrock::Threading::Async<T>{std::make_shared<ReadyAsyncResult<T>>(std::move(value))};
}

} // namespace bedlink::network
