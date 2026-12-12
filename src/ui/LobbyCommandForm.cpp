#include "ui/LobbyCommandForm.h"

#include "mod/Global.h"
#include "network/NetherNetHooks.h"
#include "signaling/LobbyClient.h"

#include "ll/api/service/Bedrock.h"
#include "ll/api/thread/ClientThreadExecutor.h"
#include "ll/api/thread/ServerThreadExecutor.h"
#include "ll/api/ui/form/CustomForm.h"
#include "mc/client/game/ClientInstance.h"
#include "mc/client/player/LocalPlayer.h"
#include "mc/legacy/ActorUniqueID.h"
#include "mc/world/level/Level.h"
#include <nlohmann/json.hpp>
#include <winrt/base.h>

namespace bedlink::ui {
namespace {
std::string label(std::string_view key) { return std::string(tr(key)); }

struct FormView {
    ll::ui::ObservableString  status{""}, rooms{""}, notice{""};
    ll::ui::ObservableBoolean canCreate{false}, canLeave{false};
    ll::ui::ObservableString  leaveLabel{""};

    void update(nlohmann::json const& state) {
        auto const& room = state.at("room").get_ref<std::string const&>();
        bool online = state.at("status") == "online";
        bool pending = state.at("pending").get<bool>();
        bool hosting = state.at("hosting").get<bool>();
        bool announcement = state.at("announcement").get<bool>();
        auto message = state.at("retryMessage").get<std::string>();
        if (message.empty()) {
            message = online ? label("page.online") : state.at("status") == "offline"
                ? label("lobby.offline") : label("page.connecting");
        }
        if (!room.empty()) message += "\n" + label("page.room_id") + "  " + room;
        if (pending) message += "\n" + label("form.pending");
        if (online && room.empty() && !hosting) message += "\n" + label("page.need_host");
        if (online && hosting && room.empty() && !announcement) message += "\n" + label("form.waiting_world");
        if (auto error = state.at("error").get<std::string>(); !error.empty()) message += "\n" + error;
        status.setData(std::move(message));
        canCreate.setData(online && hosting && announcement && room.empty() && !pending);
        canLeave.setData(online && !room.empty() && !pending);
        leaveLabel.setData(label(state.at("host").get<bool>() ? "page.close_room" : "page.leave"));

        std::string list;
        for (auto const& entry : state.at("rooms")) {
            if (!list.empty()) list += '\n';
            list += entry.at("roomName").get_ref<std::string const&>() + "  ·  " + entry.at("roomId").get<std::string>();
        }
        if (online && list.empty()) list = label("page.empty");
        rooms.setData(std::move(list));
    }
};

// 大厅操作在客户端执行，DDUI 的可观察值只在本地服务端线程更新。
void runAction(std::weak_ptr<FormView> view, std::function<std::string()> action) {
    ll::thread::ClientThreadExecutor::getDefault().execute([view, action = std::move(action)] {
        std::string result;
        try {
            result = action();
        } catch (std::exception const& e) {
            result = tr("lobby.error", e.what());
        }
        ll::thread::ServerThreadExecutor::getDefault().execute([view, result = std::move(result)] {
            if (auto current = view.lock()) {
                current->notice.setData(result);
                current->update(signaling::lobbyPageState());
            }
        });
    });
}

void showForm(Player& player) {
    network::refreshWorldAnnouncement();
    auto state = signaling::lobbyPageState();
    auto view = std::make_shared<FormView>();
    view->update(state);
    auto form = std::make_shared<ll::ui::CustomForm>(player, label("page.title"));
    ll::ui::ObservableString name{"", {.clientWritable = true}};
    ll::ui::ObservableString address{state.at("address").get<std::string>(), {.clientWritable = true}};
    ll::ui::ObservableBoolean automatic{state.at("autoConnect").get<bool>(), {.clientWritable = true}};

    form->label(view->status)
        .label(view->notice)
        .button(label("form.connect"), [view] {
            runAction(view, [] { return label(signaling::connectLobby() ? "page.online" : "page.connecting"); });
        })
        .button(label("form.refresh"), [view] {
            view->notice.setData("");
            network::refreshWorldAnnouncement();
            view->update(signaling::lobbyPageState());
        })
        .textField(label("page.room_name"), name, {.visible = view->canCreate})
        .button(label("page.create"), [view, name] {
            runAction(view, [value = name.getData()] {
                auto first = value.find_first_not_of(" \t\r\n");
                if (first == std::string::npos) return label("lobby.room_name_required");
                auto room = value.substr(first, value.find_last_not_of(" \t\r\n") - first + 1);
                auto error = signaling::lobbyPageAction("create", room);
                return error.empty() ? label("form.pending") : error;
            });
        }, {.visible = view->canCreate})
        .button(view->leaveLabel, [view] {
            runAction(view, [] {
                auto error = signaling::lobbyPageAction("leave", {});
                return error.empty() ? label("form.pending") : error;
            });
        }, {.visible = view->canLeave})
        .header(label("form.rooms"))
        .label(view->rooms)
        .label(label("form.join_hint"))
        .header(label("page.settings"))
        .textField(label("settings.address"), address)
        .toggle(label("settings.auto"), automatic)
        .button(label("settings.apply"), [view, address, automatic] {
            runAction(view, [url = address.getData(), autoConnect = automatic.getData()] {
                if (!signaling::validLobbyAddress(std::wstring(winrt::to_hstring(url)))) return label("settings.invalid");
                return label(signaling::applyLobbySettings(url, autoConnect) ? "page.saved" : "settings.save_failed");
            });
        })
        .closeButton();
    auto result = form->show([form](ll::ui::CustomForm::Result) {});
    if (!result) player.sendMessage(tr("form.open_failed", result.error().message()));
}
} // namespace

bool openLobbyCommandForm() {
    auto client = ll::service::getClientInstance();
    auto* local = client ? client->getLocalPlayer() : nullptr;
    if (!local || !ll::service::getServerInstance()) return false;
    ll::thread::ServerThreadExecutor::getDefault().execute([id = local->getOrCreateUniqueID()] {
        auto level = ll::service::getLevel();
        if (auto* player = level ? level->getPlayer(id) : nullptr) showForm(*player);
    });
    return true;
}
} // namespace bedlink::ui
