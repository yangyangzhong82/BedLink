#include "ui/LobbySettings.h"

#include "mod/Global.h"
#include "signaling/LobbyClient.h"
#include "ui/LobbySettingsResource.h"

#include "ll/api/event/EventBus.h"
#include "ll/api/event/input/KeyInputEvent.h"
#include "ll/api/thread/ClientThreadExecutor.h"
#include <Windows.h>
#include <mutex>
#include <thread>
#include <winrt/Windows.Foundation.h>

extern "C" IMAGE_DOS_HEADER __ImageBase;

namespace bedlink::ui {
namespace {
struct SettingsDialog {
    std::string url;
    bool        autoConnect;
    HWND        window = nullptr;
};

constexpr UINT                  savedMessage    = WM_APP + 1;
constexpr UINT                  activateMessage = WM_APP + 2;
std::mutex                      dialogMutex;
std::shared_ptr<SettingsDialog> active;
std::jthread                    dialogThread;
ll::event::ListenerPtr          hotkey;
bool                            enabled = false;

void setText(HWND window, int control, std::string_view key) {
    SetDlgItemTextW(window, control, winrt::to_hstring(tr(key)).c_str());
}

INT_PTR CALLBACK dialogProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    switch (message) {
    case activateMessage:
        SetForegroundWindow(window);
        return TRUE;
    case WM_INITDIALOG: {
        auto* settings = reinterpret_cast<SettingsDialog*>(lParam);
        {
            std::lock_guard lock(dialogMutex);
            if (active.get() != settings) {
                PostMessageW(window, WM_CLOSE, 0, 0);
                return TRUE;
            }
            settings->window = window;
        }
        SetWindowTextW(window, winrt::to_hstring(tr("settings.title")).c_str());
        setText(window, IDC_LOBBY_ADDRESS_LABEL, "settings.address");
        setText(window, IDC_LOBBY_AUTOCONNECT, "settings.auto");
        setText(window, IDOK, "settings.apply");
        setText(window, IDCANCEL, "settings.cancel");
        SetDlgItemTextW(window, IDC_LOBBY_ADDRESS, winrt::to_hstring(settings->url).c_str());
        CheckDlgButton(window, IDC_LOBBY_AUTOCONNECT, settings->autoConnect ? BST_CHECKED : BST_UNCHECKED);
        return TRUE;
    }
    case WM_COMMAND:
        if (LOWORD(wParam) == IDCANCEL) {
            DestroyWindow(window);
            return TRUE;
        }
        if (LOWORD(wParam) == IDOK) {
            if (!IsWindowEnabled(GetDlgItem(window, IDOK))) return TRUE;
            HWND         edit = GetDlgItem(window, IDC_LOBBY_ADDRESS);
            std::wstring address(GetWindowTextLengthW(edit) + 1, L'\0');
            address.resize(GetWindowTextW(edit, address.data(), static_cast<int>(address.size())));
            auto url = signaling::resolveLobbyAddress(winrt::to_string(address));
            if (!signaling::validLobbyAddress(std::wstring(winrt::to_hstring(url)))) {
                setText(window, IDC_LOBBY_STATUS, "settings.invalid");
                SetFocus(edit);
                return TRUE;
            }
            SetDlgItemTextW(window, IDC_LOBBY_ADDRESS, winrt::to_hstring(url).c_str());
            bool autoConnect = IsDlgButtonChecked(window, IDC_LOBBY_AUTOCONNECT) == BST_CHECKED;
            EnableWindow(GetDlgItem(window, IDOK), FALSE);
            std::shared_ptr<SettingsDialog> dialog;
            {
                std::lock_guard lock(dialogMutex);
                if (!active || active->window != window) return TRUE;
                dialog = active;
            }
            ll::thread::ClientThreadExecutor::getDefault().execute(
                [dialog, url = std::move(url), autoConnect] {
                    std::lock_guard lock(dialogMutex);
                    if (dialog != active || !dialog->window) return;
                    bool ok = signaling::applyLobbySettings(url, autoConnect);
                    PostMessageW(dialog->window, savedMessage, ok, 0);
                }
            );
            return TRUE;
        }
        break;
    case savedMessage:
        if (wParam) DestroyWindow(window);
        else {
            setText(window, IDC_LOBBY_STATUS, "settings.save_failed");
            EnableWindow(GetDlgItem(window, IDOK), TRUE);
        }
        return TRUE;
    case WM_CLOSE:
        DestroyWindow(window);
        return TRUE;
    case WM_DESTROY: {
        std::lock_guard lock(dialogMutex);
        if (active && active->window == window) active->window = nullptr;
        PostQuitMessage(0);
        return TRUE;
    }
    }
    return FALSE;
}

void runDialog(HWND owner, std::shared_ptr<SettingsDialog> const& dialog) {
    winrt::init_apartment(winrt::apartment_type::single_threaded);
    HWND window = CreateDialogParamW(
        reinterpret_cast<HINSTANCE>(&__ImageBase),
        MAKEINTRESOURCEW(IDD_LOBBY_SETTINGS),
        owner,
        dialogProc,
        reinterpret_cast<LPARAM>(dialog.get())
    );
    if (window) {
        ShowWindow(window, SW_SHOW);
        SetForegroundWindow(window);
        MSG msg;
        while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
            if (!IsDialogMessageW(window, &msg)) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
        }
    } else {
        auto error = GetLastError();
        std::lock_guard lock(dialogMutex);
        if (active == dialog) logger.error(tr("settings.open_failed", error));
    }
    winrt::uninit_apartment();
}

void waitForDialog(std::jthread& worker) {
    if (!worker.joinable()) return;
    // 创建或销毁有所有者的窗口时，系统可能同步向游戏窗口发送消息。
    HANDLE thread = worker.native_handle();
    while (MsgWaitForMultipleObjects(1, &thread, FALSE, INFINITE, QS_SENDMESSAGE) == WAIT_OBJECT_0 + 1) {
        MSG msg;
        PeekMessageW(&msg, nullptr, 0, 0, PM_NOREMOVE | PM_QS_SENDMESSAGE);
    }
    worker.join();
}
} // namespace

void openLobbySettings() {
    HWND  owner   = GetForegroundWindow();
    DWORD process = 0;
    GetWindowThreadProcessId(owner, &process);
    if (!owner || process != GetCurrentProcessId()) return;
    ll::thread::ClientThreadExecutor::getDefault().execute([owner] {
        std::jthread previous;
        std::lock_guard lock(dialogMutex);
        if (!enabled) return;
        if (active) {
            if (active->window) PostMessageW(active->window, activateMessage, 0, 0);
            return;
        }
        auto dialog = std::make_shared<SettingsDialog>(SettingsDialog{config.signalingUrl, config.autoConnect});
        // active 在工作线程收尾时才清空，上一条线程在释放锁后回收。
        previous = std::move(dialogThread);
        dialogThread = std::jthread([owner, dialog] {
            try {
                runDialog(owner, dialog);
            } catch (winrt::hresult_error const& e) {
                std::lock_guard lock(dialogMutex);
                if (dialog == active) logger.error(tr("settings.open_failed", e.code().value));
            }
            std::lock_guard lock(dialogMutex);
            if (dialog == active) active.reset();
        });
        active = dialog;
    });
}

void enableLobbySettings() {
    auto listener = ll::event::EventBus::getInstance().emplaceListener<ll::event::KeyInputEvent>(
        [](ll::event::KeyInputEvent& event) {
            if (event.keyCode() != config.toggleHotkeyVk) return;
            event.cancel();
            if (event.isDown()) openLobbySettings();
        }
    );
    std::lock_guard lock(dialogMutex);
    hotkey  = std::move(listener);
    enabled = true;
}

void disableLobbySettings() {
    ll::event::ListenerPtr listener;
    std::jthread worker;
    {
        std::lock_guard lock(dialogMutex);
        enabled  = false;
        listener = std::move(hotkey);
        if (active && active->window) PostMessageW(active->window, WM_CLOSE, 0, 0);
        active.reset();
        worker = std::move(dialogThread);
    }
    if (listener) ll::event::EventBus::getInstance().removeListener(listener);
    waitForDialog(worker);
}
} // namespace bedlink::ui
