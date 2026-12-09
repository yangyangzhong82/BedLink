#include "ui/LobbyPage.h"

#include "ll/api/memory/Hook.h"
#include "ll/api/thread/ClientThreadExecutor.h"
#include "mc/client/gui/oreui/resources/ResourceRequest.h"
#include "mc/client/gui/oreui/resources/ResourceResponse.h"
#include "mc/client/gui/oreui/resources/handlers/HybridResourceHandler.h"
#include "mc/external/gameface/cohtml/IAsyncResourceResponse.h"
#include "mod/Global.h"
#include "signaling/LobbyClient.h"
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

// 仅匹配 1.26.60.05 已核对的菜单资源与设置页内容。
constexpr std::string_view menuBundle = "index-018f0e6740b840233f22.js";
constexpr std::string_view lobbyComponent = "function sde(){";
constexpr std::string_view lobbyButtons   = "imgSrc:Hce};l.push(e)}return l";
constexpr std::string_view lobbyContent   = "return t.createElement(Dce.Provider,{value:a}";
constexpr std::string_view settingsComponent = "function _ge(){";
constexpr std::string_view settingsNav =
    "t.createElement(AR.Column,{wideSize:4,narrowSize:3},t.createElement(mpe,{selectedTab:n,tabs:a}))";
constexpr std::string_view settingsItem = "function dpe({item:e,selectedTabFacet:n}){";
constexpr std::string_view settingsSelect = "onSelect:m,narrationText:u";
constexpr std::string_view settingsLoading = "t.createElement(re,{when:d},t.createElement(az.Component,{title:p}))";
constexpr std::string_view settingsContent =
    "t.createElement(AR.Column,{wideSize:8,narrowSize:5,innerRef:r},t.createElement(Bge,{contentContainerRef:r},"
    "t.createElement(Sge,{selectedTab:n,tabs:a})))";

struct Page {
    std::string      path, script;
    std::mutex       mutex;
    std::deque<Json> results;
    bool             enabled = true;
};

std::atomic<std::shared_ptr<Page>> page;

std::string loadScript(std::string const& path) {
    auto module   = reinterpret_cast<HMODULE>(&__ImageBase);
    auto resource = FindResourceW(module, MAKEINTRESOURCEW(IDR_LOBBY_PAGE), RT_RCDATA);
    if (!resource) return {};
    auto* data = static_cast<char const*>(LockResource(LoadResource(module, resource)));
    if (!data) return {};
    std::string script(data, SizeofResource(module, resource));
    Json        labels;
    for (auto key :
         {"title",
          "settings",
          "back",
          "empty",
          "join",
          "leave",
          "on",
          "off",
          "unavailable",
          "loading",
          "online",
          "offline",
          "connecting",
          "create_room",
          "settings_entry",
          "room_name",
          "create",
          "room_active",
          "room_host",
          "room_players",
          "room_id",
          "close_room",
          "need_host"}) {
        labels[key] = tr(std::string("page.") + key);
    }
    for (auto key : {"address", "auto", "apply"}) labels[key] = tr(std::string("settings.") + key);
    constexpr std::string_view marker = "__BEDLINK_OPTIONS__";
    auto                       pos    = script.find(marker);
    if (pos == std::string::npos) return {};
    script.replace(
        pos,
        marker.size(),
        Json{
            {"path",   "/hbui/" + path},
            {"labels", labels         }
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

bool insertLobbyPage(std::string& js, Page const& p) {
    auto start = js.find(lobbyComponent);
    if (start == std::string::npos) return false;
    auto row = js.find(lobbyButtons, start);
    auto body = js.find(lobbyContent, start);
    if (row == std::string::npos || body == std::string::npos || body < row) return false;
    js.insert(body, "if(bedlinkOpen)return t.createElement(bedlinkPage.Panel,{close:()=>bedlinkShow(false),react:t});");
    js.insert(
        row + lobbyButtons.size() - std::string_view("return l").size(),
        "l.unshift({variant:'secondary',text:bedlinkPage.title,narrationSuffix:bedlinkPage.title,"
        "onClick:()=>bedlinkShow(true)});"
    );
    js.insert(start + lobbyComponent.size(), "const [bedlinkOpen,bedlinkShow]=t.useState(false);" + p.script);
    return true;
}

bool insertSettingsPage(std::string& js, Page const& p) {
    auto item = js.find(settingsItem);
    auto select = js.find(settingsSelect, item);
    auto loading = js.find(settingsLoading, item);
    auto start = js.find(settingsComponent);
    auto render = js.find("return t.createElement(aQ,", start);
    auto nav = js.find(settingsNav, render);
    auto body = js.find(settingsContent, nav);
    if (!(item < select && select < loading && loading < start && start < render && render < nav && nav < body)
        || body == std::string::npos) return false;

    js.replace(body, settingsContent.size(),
        "t.createElement(AR.Column,{wideSize:8,narrowSize:5,innerRef:r},bedlinkOpen?"
        "t.createElement(bedlinkPage.SettingsCreatePanel,{close:()=>bedlinkShow(false),react:t}):"
        "t.createElement(Bge,{contentContainerRef:r},t.createElement(Sge,{selectedTab:n,tabs:a})))");
    js.replace(nav, settingsNav.size(),
        "t.createElement(AR.Column,{wideSize:4,narrowSize:3},t.createElement(bedlinkSettingsContext.Provider,"
        "{value:{show:bedlinkShow,label:bedlinkPage.labels.create_room}},"
        "t.createElement(mpe,{selectedTab:bedlinkSelected,tabs:a})))");
    js.insert(render, "const bedlinkSelected=k(value=>bedlinkOpen?'bedlink-create-room':value,[bedlinkOpen],[n]);");
    js.insert(start + settingsComponent.size(), "const [bedlinkOpen,bedlinkShow]=t.useState(false);" + p.script);
    js.insert(loading,
        "bedlink&&t.createElement(re,{when:bedlinkMultiplayer},t.createElement(XJ.ListItem,"
        "{value:bedlinkValue,selected:bedlinkActive,onSelect:()=>bedlink.show(true),"
        "narrationText:bedlinkLabel,inputLegend:a('.inputLegend'),gamepadAlias:cpe+'-bedlink-create-room'},"
        "t.createElement(XJ.ItemCell,null,t.createElement(spe,{src:b,selected:bedlinkActive,isGrayscale:g,isAccountTab:h})),"
        "t.createElement(XJ.ItemMain,null,t.createElement(Qd,{type:'body',overflowEllipsis:true},bedlink.label)))),");
    js.replace(select, settingsSelect.size(),
        "onSelect:value=>{if(bedlink)bedlink.show(false);m(value)},narrationText:u");
    js.insert(item + settingsItem.size(),
        "const bedlink=t.useContext(bedlinkSettingsContext),"
        "bedlinkValue=Q('bedlink-create-room'),bedlinkLabel=Q(bedlink?bedlink.label:''),"
        "bedlinkMultiplayer=k(item=>item.value.toLowerCase().replace(/-jsonui$/,'')==='multiplayer',[],[e]),"
        "bedlinkActive=k(tab=>tab==='bedlink-create-room',[],[n]);");
    js.insert(item, "const bedlinkSettingsContext=t.createContext(null);");
    return true;
}

bool insertPages(std::string& js, Page const& p) {
    return insertLobbyPage(js, p) && insertSettingsPage(js, p);
}

bool writeBytes(Response& response, std::string const& data) {
    if (data.empty()) return true;
    auto* buffer = response.GetSpace(data.size());
    if (!buffer) return false;
    std::memcpy(buffer, data.data(), data.size());
    return true;
}

Json decodeAction(std::string_view hex) {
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
    return Json::parse(bytes, nullptr, false);
}

Json pageRequest(std::shared_ptr<Page> const& p, std::string_view filename) {
    // 文件名尾部为本次请求的时间和序号，避免 Gameface 复用旧的房间快照。
    auto dot   = filename.find('.');
    auto route = filename.substr(0, dot);
    if (route.starts_with("state-")) {
        auto            state = signaling::lobbyPageState();
        std::lock_guard lock(p->mutex);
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
    ll::thread::ClientThreadExecutor::getDefault().execute([p, args = std::move(args)] {
        std::lock_guard lock(p->mutex);
        if (!p->enabled) return;
        std::string message;
        bool        saved = false;
        try {
            auto kind = args.at("kind").get<std::string>();
            if (kind == "save") {
                auto url = args.at("address").get<std::string>();
                if (!signaling::validLobbyAddress(std::wstring(winrt::to_hstring(url))))
                    message = tr("settings.invalid");
                else if (!(saved = signaling::applyLobbySettings(url, args.at("automatic").get<bool>()))) {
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
            {"id",      args.at("id")},
            {"message", message      },
            {"saved",   saved        }
        });
    });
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
    if (url.ends_with(menuBundle) && !request.mRange.get()) {
        ScriptResponse             capture(native);
        Gameface::ResourceResponse wrapped{};
        wrapped.mResponse = &capture;
        auto status       = origin(request, wrapped);
        if (status != Status::Success || capture.bytes.empty()) return status;
        auto modified = capture.bytes;
        if (!insertPages(modified, *p)) {
            logger.warn(tr("page.settings_unsupported"));
        } else {
            capture.bytes = std::move(modified);
        }
        return writeBytes(native, capture.bytes) ? Status::Success : Status::Failure;
    }
    auto pos = url.find(p->path);
    if (pos == std::string_view::npos || !url.ends_with(".json")) return origin(request, response);
    auto result = pageRequest(p, url.substr(pos + p->path.size()));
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
