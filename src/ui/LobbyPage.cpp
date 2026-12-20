#include "ui/LobbyPage.h"

#include "ll/api/memory/Hook.h"
#include "mc/client/gui/oreui/resources/ResourceRequest.h"
#include "mc/client/gui/oreui/resources/ResourceResponse.h"
#include "mc/client/gui/oreui/resources/handlers/HybridResourceHandler.h"
#include "mc/external/gameface/cohtml/IAsyncResourceResponse.h"
#include "mod/Global.h"
#include "mod/JoinDiagnostics.h"
#include "signaling/LobbyClient.h"
#include "ui/OreUIInjection.h"
#include "ui/LobbySettingsResource.h"
#include <Windows.h>
#include <atomic>
#include <charconv>
#include <deque>
#include <mutex>
#include <nlohmann/json.hpp>
#include <random>
#include <winrt/base.h>

extern "C" IMAGE_DOS_HEADER __ImageBase;

namespace bedlink::ui {
namespace {
using Json     = nlohmann::json;
using Status   = Gameface::ResourceHandlerStatus;
using Response = cohtml::IAsyncResourceResponse;
constexpr std::string_view legacyMenuBundle = "index-018f0e6740b840233f22.js";

bool isMenuBundle(std::string_view url) {
    return url.find("/hbui/index-") != std::string_view::npos;
}

struct Page {
    std::string      path, script;
    std::mutex       mutex;
    std::deque<Json> actions;
    std::deque<Json> results;
    bool             enabled = true;
};

std::atomic<std::shared_ptr<Page>> page;

Json pageLabels(std::string const& language) {
    auto tr = [&language](std::string_view key) { return I18n::getInstance().getForLanguage(key, language); };
    Json labels;
    for (auto key :
         {"title",
          "settings",
          "back",
          "empty",
          "public_rooms",
          "layout_grid",
          "layout_list",
          "empty_hint",
          "join",
          "leave",
          "on",
          "off",
          "unavailable",
          "loading",
          "online",
          "offline",
          "connecting",
          "retrying",
          "unconfigured",
          "configure",
          "connect",
          "cancel_connect",
          "cancel_join",
          "strategy",
          "strategy_auto",
          "strategy_preferDirect",
          "strategy_directOnly",
          "strategy_preferRelay",
          "strategy_relayOnly",
          "diag_detached",
          "retry_now",
          "disconnect",
          "create_room",
          "creating_room",
          "room_name",
          "create",
          "room_active",
          "room_host",
          "room_players",
          "player_names",
          "room_details",
          "world",
          "mode",
          "region",
          "game_version",
          "protocol",
          "latency",
          "viewer_rtt",
          "host_rtt",
          "room_gone",
          "full",
          "room_id",
          "close_room",
          "diagnostics",
          "diag_connection",
          "diag_last_error",
          "diag_reconnect",
          "diag_no_reconnect",
          "diag_room_status",
          "diag_no_room",
          "diag_joining",
          "diag_leaving",
          "diag_guest",
          "diag_turn",
          "diag_turn_received",
          "diag_turn_missing"}) {
        labels[key] = tr(std::string("page.") + key);
    }
    for (auto key : {"address", "auto", "apply"}) labels[key] = tr(std::string("settings.") + key);
    return labels;
}

std::string loadScript(std::string const& path) {
    // 模组启用时客户端语言系统可能尚未完成初始化，脚本加载时再读取一次当前语言。
    initializeGameLanguage();
    auto module   = reinterpret_cast<HMODULE>(&__ImageBase);
    auto resource = FindResourceW(module, MAKEINTRESOURCEW(IDR_LOBBY_PAGE), RT_RCDATA);
    if (!resource) return {};
    auto* data = static_cast<char const*>(LockResource(LoadResource(module, resource)));
    if (!data) return {};
    std::string script(data, SizeofResource(module, resource));
    constexpr std::string_view marker = "__BEDLINK_OPTIONS__";
    auto                       pos    = script.find(marker);
    if (pos == std::string::npos) return {};
    auto const& language = I18n::getInstance().getLanguage();
    script.replace(
        pos,
        marker.size(),
        Json{
            {"path",     "/hbui/" + path     },
            {"language", language            },
            {"labels",   pageLabels(language)}
    }.dump(-1, ' ', true)
    );
    return script;
}

// 原版 HybridResourceHandler 在返回前通过 GetSpace 填充菜单脚本，资源代理随后统一 Finish。
struct ScriptResponse final : Response {
    Response&   downstream;
    std::string bytes;
    explicit ScriptResponse(Response& downstream) : downstream(downstream) {}
    void* GetSpace(uint64 size) override {
        bytes.resize(size);
        return bytes.data();
    }
    void ReceiveUserImage(UserImageData const& image) override { downstream.ReceiveUserImage(image); }
    void ReceiveOptimizedData(cohtml::DataBuffer const* data) override { downstream.ReceiveOptimizedData(data); }
    void SignalProgress() override { downstream.SignalProgress(); }
    void SetStatus(ushort status) override { downstream.SetStatus(status); }
    void SetResponseURL(char const* url) override { downstream.SetResponseURL(url); }
    void SetHeader(char const* name, char const* value) override { downstream.SetHeader(name, value); }
    void Finish(Response::Status status) override { downstream.Finish(status); }
};

bool writeBytes(Response& response, std::string const& data) {
    if (data.empty()) return true;
    auto* buffer = response.GetSpace(data.size());
    if (!buffer) return false;
    std::memcpy(buffer, data.data(), data.size());
    return true;
}

Json parseActionBytes(std::string const& bytes) {
    return Json::parse(bytes, nullptr, false);
}

Json decodeBase64Url(std::string_view encoded) {
    if (encoded.empty() || encoded.size() > 16384) return nullptr;
    std::string bytes;
    bytes.reserve(encoded.size() * 3 / 4);
    unsigned value = 0;
    int      bits = 0;
    for (auto c : encoded) {
        unsigned digit;
        if (c >= 'A' && c <= 'Z') digit = static_cast<unsigned>(c - 'A');
        else if (c >= 'a' && c <= 'z') digit = static_cast<unsigned>(c - 'a' + 26);
        else if (c >= '0' && c <= '9') digit = static_cast<unsigned>(c - '0' + 52);
        else if (c == '-' || c == '+') digit = 62;
        else if (c == '_' || c == '/') digit = 63;
        else return nullptr;
        value = (value << 6) | digit;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            bytes.push_back(static_cast<char>((value >> bits) & 0xff));
        }
    }
    return parseActionBytes(bytes);
}

Json decodeLegacyHex(std::string_view hex) {
    if (hex.empty() || hex.size() % 2 || hex.size() > 16384) return nullptr;
    std::string bytes;
    bytes.reserve(hex.size() / 2);
    for (size_t i = 0; i < hex.size(); i += 2) {
        unsigned char value;
        auto          end = hex.data() + i + 2;
        auto [ptr, ec]    = std::from_chars(end - 2, end, value, 16);
        if (ec != std::errc{} || ptr != end) return nullptr;
        bytes.push_back(static_cast<char>(value));
    }
    return parseActionBytes(bytes);
}

Json decodeAction(std::string_view encoded) {
    if (encoded.starts_with("b64-")) return decodeBase64Url(encoded.substr(4));
    return decodeLegacyHex(encoded);
}

Json pageRequest(std::shared_ptr<Page> const& p, std::string_view filename) {
    // 文件名尾部为本次请求的时间和序号，避免 Gameface 复用旧的房间快照。
    auto dot   = filename.find('.');
    auto route = filename.substr(0, dot);
    if (route.starts_with("diag-")) {
        logger.error("OreUI settings console error: {}", route.substr(5));
        return {{"ok", true}};
    }
    if (route.starts_with("labels-")) {
        auto const& language = I18n::getInstance().getLanguage();
        if (route.substr(7) == language) return Json::object();
        return {{"language", language}, {"labels", pageLabels(language)}};
    }
    if (route.starts_with("state-")) {
        std::lock_guard lock(p->mutex);
        auto            state = signaling::lobbyPageState();
        for (auto const& result : p->results) {
            if (result.at("id").get_ref<std::string const&>() == route.substr(6)) {
                state["result"] = result;
                break;
            }
        }
        return state;
    }
    auto args = route.starts_with("act-") ? decodeAction(route.substr(4)) : Json(nullptr);
    if (!args.is_object() || !args.contains("id") || !args["id"].is_string() || !args.contains("kind")
        || !args["kind"].is_string()) {
        return {
            {"failure", tr("page.unavailable")}
        };
    }
    {
        std::lock_guard lock(p->mutex);
        if (!p->enabled) return {{"failure", tr("page.unavailable")}};
        if (args.at("kind") == "join_panel_close") {
            diag::write("join_panel_close_requested");
            return Json::object();
        }
        p->actions.push_back(std::move(args));
    }
    return Json::object();
}

LL_TYPE_INSTANCE_HOOK(
    LobbyResourceHook,
    ll::memory::HookPriority::Normal,
    OreUI::HybridResourceHandler,
    &OreUI::HybridResourceHandler::$onResourceRequest,
    Status,
    Gameface::ResourceRequest const& request,
    Gameface::ResourceResponse&      response
) {
    auto p = page.load();
    if (!p || !response.mResponse) return origin(request, response);
    auto&            native = *response.mResponse;
    std::string_view url    = request.mUrl.get();
    auto query = url.find_first_of("?#");
    auto resourceUrl = url.substr(0, query);
    bool const legacyBundle = url.find(legacyMenuBundle) != std::string_view::npos;
    if ((resourceUrl.ends_with(".js") || legacyBundle) && !request.mRange.get()) {
        ScriptResponse             capture(native);
        Gameface::ResourceResponse wrapped{};
        wrapped.mResponse = &capture;
        auto status       = origin(request, wrapped);
        if (status != Status::Success || capture.bytes.empty()) return status;
        auto injection = oreui::injectPages(std::move(capture.bytes), p->script);
        capture.bytes = std::move(injection.source);
        if (injection.worlds || injection.settings) {
            if (injection.worlds) logger.info("{} [{}]", tr("page.world_injected"), std::string(url));
            if (injection.settings) logger.info("{} [{}]", tr("page.settings_injected"), std::string(url));
        }
        if (isMenuBundle(url) || legacyBundle) {
            if (!injection.worlds) logger.warn("{} [{}]", tr("page.unsupported"), std::string(url));
            if (!injection.settings) logger.warn("{} [{}]", tr("page.settings_unsupported"), std::string(url));
        }
        return writeBytes(native, capture.bytes) ? Status::Success : Status::Failure;
    }
    auto pos = resourceUrl.find(p->path);
    if (pos == std::string_view::npos || !resourceUrl.ends_with(".json")) return origin(request, response);
    auto result = pageRequest(p, resourceUrl.substr(pos + p->path.size()));
    native.SetHeader("Content-Type", "application/json; charset=utf-8");
    native.SetHeader("Cache-Control", "no-store");
    return writeBytes(native, result.dump(-1, ' ', true, Json::error_handler_t::replace)) ? Status::Success
                                                                                          : Status::Failure;
}
} // namespace

void enableLobbyPage() {
    auto               p = std::make_shared<Page>();
    std::random_device random;
    p->path   = fmt::format("bedlink-{:08x}{:08x}{:08x}{:08x}/", random(), random(), random(), random());
    p->script = loadScript(p->path);
    if (p->script.empty()) {
        logger.error(tr("page.unavailable"));
        return;
    }
    page.store(std::move(p));
    LobbyResourceHook::hook();
}

// 设置打开时世界可能暂停，OreUI 操作由客户端帧更新执行。
void updateLobbyPage() {
    auto p = page.load();
    if (!p) return;
    std::lock_guard lock(p->mutex);
    if (!p->enabled || p->actions.empty()) return;
    auto args = std::move(p->actions.front());
    p->actions.pop_front();

    std::string message;
    bool        saved = false;
    try {
        auto kind = args.at("kind").get<std::string>();
        if (kind == "save") {
            auto url = signaling::resolveLobbyAddress(args.at("address").get<std::string>());
            if (!signaling::validLobbyAddress(std::wstring(winrt::to_hstring(url))))
                message = tr("settings.invalid");
            else if (!(saved = signaling::applyLobbySettings(
                         url, args.at("automatic").get<bool>(), args.value("strategy", std::string{})))) {
                message = tr("settings.save_failed");
            } else message = tr("page.saved");
        } else {
            message = signaling::lobbyPageAction(kind, args.value("room", std::string{}));
        }
    } catch (std::exception const& e) {
        logger.warn(tr("lobby.error", e.what()));
        message = tr("page.unavailable");
    } catch (winrt::hresult_error const&) {
        message = tr("settings.invalid");
    }
    if (p->results.size() >= 32) p->results.pop_front();
    p->results.push_back({
        {"id",      std::move(args.at("id"))},
        {"message", std::move(message)      },
        {"saved",   saved                   }
    });
}

void disableLobbyPage() {
    if (auto p = page.exchange({})) {
        {
            std::lock_guard lock(p->mutex);
            p->enabled = false;
        }
        LobbyResourceHook::unhook();
    }
}
} // namespace bedlink::ui
