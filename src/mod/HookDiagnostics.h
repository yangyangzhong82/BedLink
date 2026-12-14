#pragma once

#include "mod/JoinDiagnostics.h"
#include "ll/api/memory/Hook.h"
#include <optional>

namespace bedlink::diag {

// 让 LL 仍负责暂停线程、引用计数和成对卸载。暂停期间只保留原始返回码，不做文件 I/O。
template <class Hook, auto Name>
struct ObservedHook {
    inline static auto& _AutoHookCount = Hook::_AutoHookCount;
    inline static std::optional<int> result;

    static int hook(bool suspend) {
        result = Hook::hook(suspend);
        return *result;
    }
    static bool unhook(bool suspend) { return Hook::unhook(suspend); }
    static void report() {
        if (result) event("hook_register name={} ll_result={}", Name(), *result);
        else event("hook_register name={} already_requested", Name());
        result.reset();
    }
};

template <class... Hooks>
struct ObservedRegistrar : ll::memory::HookRegistrar<Hooks...> {
    static void hook() {
        ll::memory::HookRegistrar<Hooks...>::hook();
        (Hooks::report(), ...);
    }
};

} // namespace bedlink::diag

#define BEDLINK_OBSERVE(Hook) ::bedlink::diag::ObservedHook<Hook, [] { return #Hook; }>
