#ifndef TRAY_ICON_H
#define TRAY_ICON_H

#ifdef _WIN32

#include <windows.h>
#include <tchar.h>
#include <atomic>

#define WM_TRAYMESSAGE (WM_USER + 100)

extern std::atomic<bool> g_running;

class TrayIcon {
private:
    HWND hwnd;
    NOTIFYICONDATA nid;
    bool visible;
    bool console_hidden;

    static LRESULT CALLBACK WindowProc(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam) {
        TrayIcon* tray = reinterpret_cast<TrayIcon*>(GetWindowLongPtr(hwnd, GWLP_USERDATA));
        
        if (uMsg == WM_TRAYMESSAGE) {
            if (lParam == WM_LBUTTONDBLCLK) {
                if (tray) tray->toggleConsole();
                return TRUE;
            } else if (lParam == WM_RBUTTONUP) {
                if (tray) tray->showContextMenu();
                return TRUE;
            } else if (lParam == WM_CONTEXTMENU) {
                if (tray) tray->showContextMenu();
                return TRUE;
            }
        } else if (uMsg == WM_DESTROY) {
            PostQuitMessage(0);
            return 0;
        }
        
        return DefWindowProc(hwnd, uMsg, wParam, lParam);
    }

    void toggleConsole() {
        HWND console = GetConsoleWindow();
        if (console_hidden) {
            ShowWindow(console, SW_SHOW);
            console_hidden = false;
        } else {
            ShowWindow(console, SW_HIDE);
            console_hidden = true;
        }
    }

    void showContextMenu() {
        HMENU hMenu = CreatePopupMenu();
        AppendMenu(hMenu, MF_STRING, 1, TEXT("Open Nat"));
        AppendMenu(hMenu, MF_STRING, 2, TEXT("Exit"));

        POINT pt;
        GetCursorPos(&pt);

        SetForegroundWindow(hwnd);
        int cmd = TrackPopupMenu(hMenu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_BOTTOMALIGN | TPM_LEFTALIGN, pt.x, pt.y, 0, hwnd, nullptr);
        PostMessage(hwnd, WM_NULL, 0, 0);

        switch (cmd) {
            case 1: {
                toggleConsole();
                break;
            }
            case 2: {
                g_running.store(false);
                PostQuitMessage(0);
                break;
            }
        }

        DestroyMenu(hMenu);
    }

public:
    TrayIcon() : hwnd(nullptr), visible(false), console_hidden(false) {}

    bool init(const std::string& icon_path = "") {
        const TCHAR CLASS_NAME[] = TEXT("ChireNatTrayClass");
        const TCHAR WINDOW_NAME[] = TEXT("ChireNat Tray Window");

        WNDCLASS wc = {};
        wc.lpfnWndProc = WindowProc;
        wc.hInstance = GetModuleHandle(nullptr);
        wc.lpszClassName = CLASS_NAME;

        RegisterClass(&wc);

        hwnd = CreateWindowEx(
            0,
            CLASS_NAME,
            WINDOW_NAME,
            0,
            CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT,
            nullptr,
            nullptr,
            GetModuleHandle(nullptr),
            nullptr
        );

        if (!hwnd) {
            return false;
        }

        SetWindowLongPtr(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));

        memset(&nid, 0, sizeof(nid));
        nid.cbSize = sizeof(nid);
        nid.hWnd = hwnd;
        nid.uID = 1;
        nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
        nid.uCallbackMessage = WM_TRAYMESSAGE;

        HICON hIcon = nullptr;
        if (!icon_path.empty()) {
            int len = MultiByteToWideChar(CP_UTF8, 0, icon_path.c_str(), -1, nullptr, 0);
            std::wstring wpath(len, 0);
            MultiByteToWideChar(CP_UTF8, 0, icon_path.c_str(), -1, &wpath[0], len);
            hIcon = reinterpret_cast<HICON>(LoadImageW(
                nullptr,
                wpath.c_str(),
                IMAGE_ICON,
                0, 0,
                LR_LOADFROMFILE | LR_DEFAULTSIZE | LR_SHARED
            ));
        }

        if (!hIcon) {
            hIcon = LoadIcon(nullptr, IDI_APPLICATION);
        }

        nid.hIcon = hIcon;

        TCHAR tip[] = TEXT("ChireNat Client");
        _tcscpy_s(nid.szTip, _countof(nid.szTip), tip);

        visible = Shell_NotifyIcon(NIM_ADD, &nid) != FALSE;

        ShowWindow(GetConsoleWindow(), SW_HIDE);
        console_hidden = true;

        return visible;
    }

    bool updateTooltip(const std::string& tooltip) {
        if (!visible) return false;
        strncpy_s(nid.szTip, _countof(nid.szTip), tooltip.c_str(), _TRUNCATE);
        return Shell_NotifyIcon(NIM_MODIFY, &nid) != FALSE;
    }

    void cleanup() {
        if (visible) {
            Shell_NotifyIcon(NIM_DELETE, &nid);
            visible = false;
        }
        if (hwnd) {
            DestroyWindow(hwnd);
            hwnd = nullptr;
        }
        if (nid.hIcon) {
            DestroyIcon(nid.hIcon);
            nid.hIcon = nullptr;
        }
    }

    void runMessageLoop() {
        MSG msg;
        while (GetMessage(&msg, nullptr, 0, 0)) {
            TranslateMessage(&msg);
            DispatchMessage(&msg);
        }
    }

    ~TrayIcon() {
        cleanup();
    }
};

#else

class TrayIcon {
public:
    bool init(const std::string& = "") { return true; }
    bool updateTooltip(const std::string&) { return true; }
    void cleanup() {}
    void runMessageLoop() {}
};

#endif

#endif
