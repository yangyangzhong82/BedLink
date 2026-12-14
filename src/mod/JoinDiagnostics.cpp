#include "mod/JoinDiagnostics.h"

#include "mod/Entry.h"
#include "mod/Global.h"

#include <Windows.h>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>

namespace bedlink::diag {
namespace {
constexpr char build[] = "BL-D45-03 " __DATE__ " " __TIME__;
std::mutex outputMutex;
std::ofstream output;

std::string pathText(std::filesystem::path const& path) {
    auto utf8 = std::filesystem::absolute(path).u8string();
    return {reinterpret_cast<char const*>(utf8.data()), utf8.size()};
}

std::string dllPath() {
    HMODULE module{};
    if (!GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(&build[0]), &module
        )) return "unknown";
    std::wstring path(32768, L'\0');
    auto size = GetModuleFileNameW(module, path.data(), static_cast<DWORD>(path.size()));
    if (!size || size >= path.size()) return "unknown";
    path.resize(size);
    return pathText(path);
}
} // namespace

void write(std::string_view line) noexcept {
    try {
        std::lock_guard lock(outputMutex);
        if (!output.is_open() || !output) return;
        SYSTEMTIME t{};
        GetLocalTime(&t);
        output << fmt::format("{:02}:{:02}:{:02}.{:03} [tid={} attempt={}] {}\n", t.wHour, t.wMinute, t.wSecond,
                              t.wMilliseconds, GetCurrentThreadId(), guestAttempt.load(), line);
        output.flush();
    } catch (...) {}
}

void start() noexcept {
    try {
        auto& mod = Entry::getInstance().getSelf();
        auto path = mod.getModDir() / "BedLink-join.log";
        auto dll = dllPath();
        auto lang = pathText(mod.getLangDir());
        auto cfg = pathText(mod.getConfigDir() / "config.jsonc");
        logger.info("[{}] dll={} lang={} config={} trace={}", build, dll, lang, cfg, pathText(path));
        {
            std::lock_guard lock(outputMutex);
            output.open(path, std::ios::out | std::ios::trunc);
            if (!output) {
                logger.warn("[{}] cannot open diagnostic log: {}", build, pathText(path));
                return;
            }
        }
        event("build={} pid={} dll={} lang={} config={}", build, GetCurrentProcessId(), dll, lang, cfg);
        event("language={} host_template={}", I18n::getInstance().getLanguage(), I18n::getInstance().get("network.host_started"));
    } catch (...) {
        logger.warn("[{}] diagnostic log unavailable", build);
    }
}

void stop() noexcept {
    write("disabled");
    std::lock_guard lock(outputMutex);
    if (output.is_open()) output.close();
}

} // namespace bedlink::diag
