#pragma once

#include "app/IpcServer.hpp"
#include "app/RecorderEngine.hpp"
#include "core/Config.hpp"

#include <Windows.h>
#include <shellapi.h>

#include <filesystem>
#include <string>

namespace zephyrcap {

class TrayApp {
public:
    TrayApp(RecorderEngine& engine, AppConfig cfg, std::filesystem::path iniPath);
    ~TrayApp();

    int run(HINSTANCE hInstance);

private:
    static LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT handleMessage(UINT msg, WPARAM wParam, LPARAM lParam);

    void registerAllHotkeys();
    void unregisterAllHotkeys();
    void showContextMenu();
    void updateTrayTooltip();
    void showBalloon(const std::wstring& title, const std::wstring& text, DWORD infoFlags = NIIF_INFO);
    void triggerSaveReplay();
    void togglePause();
    void toggleManualRecording();
    void toggleMicMute();
    void launchSettingsApp();
    void reloadFromDisk();
    void applyStartupRegistry(bool enable);
    std::string handleIpcCommand(const std::string& cmd);

    RecorderEngine& m_engine;
    AppConfig m_cfg;
    std::filesystem::path m_iniPath;
    IpcServer m_ipc;

    HWND m_hwnd = nullptr;
    HICON m_icon = nullptr;
    NOTIFYICONDATAW m_nid{};
    bool m_trayAdded = false;
};

} // namespace zephyrcap
