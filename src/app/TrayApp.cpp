#include "app/TrayApp.hpp"
#include "core/HotkeyParser.hpp"
#include "core/Logger.hpp"

#include <cstdio>

namespace zephyrcap {

namespace {

constexpr UINT WM_TRAYICON = WM_APP + 10;
constexpr UINT WM_IPC_RELOAD = WM_APP + 11;
constexpr UINT WM_IPC_QUIT = WM_APP + 12;
constexpr UINT WM_IPC_SAVE = WM_APP + 13;
constexpr UINT WM_IPC_PAUSE = WM_APP + 14;
constexpr UINT WM_IPC_REC = WM_APP + 15;
constexpr UINT WM_IPC_MIC = WM_APP + 16;

constexpr int kHotkeySaveReplay = 1;
constexpr int kHotkeyPause = 2;
constexpr int kHotkeyRecordToggle = 3;
constexpr int kHotkeyMicMute = 4;
constexpr int kHotkeyOpenSettings = 5;

constexpr UINT kCmdSaveReplay = 1001;
constexpr UINT kCmdManualRecord = 1002;
constexpr UINT kCmdPauseResume = 1003;
constexpr UINT kCmdMicMute = 1004;
constexpr UINT kCmdOpenSettings = 1005;
constexpr UINT kCmdOpenFolder = 1006;
constexpr UINT kCmdExit = 1007;

std::wstring utf8ToWide(const std::string& s) {
    if (s.empty()) return {};
    int len = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    if (len <= 0) return {};
    std::wstring out(static_cast<size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), out.data(), len);
    return out;
}

HICON createStatusIcon(COLORREF color) {
    constexpr int sz = 16;
    BITMAPV5HEADER bi{};
    bi.bV5Size = sizeof(bi);
    bi.bV5Width = sz;
    bi.bV5Height = -sz;
    bi.bV5Planes = 1;
    bi.bV5BitCount = 32;
    bi.bV5Compression = BI_BITFIELDS;
    bi.bV5RedMask = 0x00FF0000;
    bi.bV5GreenMask = 0x0000FF00;
    bi.bV5BlueMask = 0x000000FF;
    bi.bV5AlphaMask = 0xFF000000;

    void* bits = nullptr;
    HDC hdc = GetDC(nullptr);
    HBITMAP hColor = CreateDIBSection(hdc, reinterpret_cast<BITMAPINFO*>(&bi), DIB_RGB_COLORS, &bits, nullptr, 0);
    HBITMAP hMask = CreateBitmap(sz, sz, 1, 1, nullptr);
    ReleaseDC(nullptr, hdc);

    if (bits) {
        auto* px = static_cast<uint32_t*>(bits);
        uint32_t r = GetRValue(color);
        uint32_t g = GetGValue(color);
        uint32_t b = GetBValue(color);
        for (int y = 0; y < sz; ++y) {
            for (int x = 0; x < sz; ++x) {
                float dx = (x + 0.5f) - 8.0f;
                float dy = (y + 0.5f) - 8.0f;
                float d2 = dx * dx + dy * dy;
                if (d2 <= 36.0f) {
                    px[y * sz + x] = (0xFFu << 24) | (r << 16) | (g << 8) | b;
                } else if (d2 <= 49.0f) {
                    px[y * sz + x] = 0xFF181B22u;
                } else {
                    px[y * sz + x] = 0;
                }
            }
        }
    }

    ICONINFO ii{};
    ii.fIcon = TRUE;
    ii.hbmMask = hMask;
    ii.hbmColor = hColor;
    HICON icon = CreateIconIndirect(&ii);
    DeleteObject(hColor);
    DeleteObject(hMask);
    return icon;
}

} // namespace

TrayApp::TrayApp(RecorderEngine& engine, AppConfig cfg, std::filesystem::path iniPath)
    : m_engine(engine), m_cfg(std::move(cfg)), m_iniPath(std::move(iniPath)) {}

TrayApp::~TrayApp() {
    m_ipc.stop();
    unregisterAllHotkeys();
    if (m_trayAdded) {
        Shell_NotifyIconW(NIM_DELETE, &m_nid);
        m_trayAdded = false;
    }
    if (m_icon) {
        DestroyIcon(m_icon);
        m_icon = nullptr;
    }
}

void TrayApp::registerAllHotkeys() {
    unregisterAllHotkeys();
    auto reg = [&](int id, const std::string& str) {
        auto b = HotkeyParser::parse(str);
        if (b.valid) {
            if (!RegisterHotKey(m_hwnd, id, b.modifiers | MOD_NOREPEAT, b.vk)) {
                Logger::warn("Failed to register hotkey: " + str);
            }
        }
    };
    reg(kHotkeySaveReplay, m_cfg.hotkeySaveReplay);
    reg(kHotkeyPause, m_cfg.hotkeyPause);
    reg(kHotkeyRecordToggle, m_cfg.hotkeyRecordToggle);
    reg(kHotkeyMicMute, m_cfg.hotkeyMicMute);
    reg(kHotkeyOpenSettings, m_cfg.hotkeyOpenSettings);
}

void TrayApp::unregisterAllHotkeys() {
    if (!m_hwnd) return;
    UnregisterHotKey(m_hwnd, kHotkeySaveReplay);
    UnregisterHotKey(m_hwnd, kHotkeyPause);
    UnregisterHotKey(m_hwnd, kHotkeyRecordToggle);
    UnregisterHotKey(m_hwnd, kHotkeyMicMute);
    UnregisterHotKey(m_hwnd, kHotkeyOpenSettings);
}

void TrayApp::applyStartupRegistry(bool enable) {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", 0, KEY_SET_VALUE, &key) != ERROR_SUCCESS) {
        return;
    }
    if (enable) {
        wchar_t exePath[MAX_PATH]{};
        if (GetModuleFileNameW(nullptr, exePath, MAX_PATH) > 0) {
            std::wstring val = std::wstring(L"\"") + exePath + L"\"";
            RegSetValueExW(key, L"ZephyrCapG16", 0, REG_SZ,
                           reinterpret_cast<const BYTE*>(val.c_str()),
                           static_cast<DWORD>((val.size() + 1) * sizeof(wchar_t)));
        }
    } else {
        RegDeleteValueW(key, L"ZephyrCapG16");
    }
    RegCloseKey(key);
}

int TrayApp::run(HINSTANCE hInstance) {
    if (m_cfg.coreOptimizer && m_engine.coreOptimizer()) {
        m_engine.coreOptimizer()->pinThreadToBackgroundCore();
    }
    CoreOptimizer::enableThreadEcoQoS();

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &TrayApp::wndProc;
    wc.hInstance = hInstance;
    wc.lpszClassName = L"ZephyrCapG16TrayClass";
    RegisterClassExW(&wc);

    m_hwnd = CreateWindowExW(0, wc.lpszClassName, L"ZephyrCap G16", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, hInstance, this);
    if (!m_hwnd) return 1;

    m_icon = createStatusIcon(RGB(0, 224, 150));

    m_nid.cbSize = sizeof(m_nid);
    m_nid.hWnd = m_hwnd;
    m_nid.uID = 1;
    m_nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    m_nid.uCallbackMessage = WM_TRAYICON;
    m_nid.hIcon = m_icon;
    wcsncpy_s(m_nid.szTip, L"ZephyrCap G16 - Active", _TRUNCATE);
    m_trayAdded = Shell_NotifyIconW(NIM_ADD, &m_nid) != FALSE;

    registerAllHotkeys();
    applyStartupRegistry(m_cfg.startWithWindows);
    updateTrayTooltip();

    m_ipc.start([this](const std::string& cmd) { return handleIpcCommand(cmd); }, m_engine.coreOptimizer());

    auto st = m_engine.status();
    std::wstring intro = L"Buffering " + std::to_wstring(st.targetWidth) + L"x" + std::to_wstring(st.targetHeight) +
                         L" @ " + std::to_wstring(st.targetFps) + L" FPS (" + utf8ToWide(codecToString(st.codec)) +
                         L"). Press " + utf8ToWide(m_cfg.hotkeySaveReplay) + L" to save.";
    showBalloon(L"ZephyrCap G16 Active", intro);

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    m_ipc.stop();
    return static_cast<int>(msg.wParam);
}

LRESULT CALLBACK TrayApp::wndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    TrayApp* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = static_cast<TrayApp*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->m_hwnd = hwnd;
    } else {
        self = reinterpret_cast<TrayApp*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    return self ? self->handleMessage(msg, wParam, lParam) : DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT TrayApp::handleMessage(UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_HOTKEY:
            if (wParam == kHotkeySaveReplay) triggerSaveReplay();
            else if (wParam == kHotkeyPause) togglePause();
            else if (wParam == kHotkeyRecordToggle) toggleManualRecording();
            else if (wParam == kHotkeyMicMute) toggleMicMute();
            else if (wParam == kHotkeyOpenSettings) launchSettingsApp();
            return 0;

        case WM_TRAYICON:
            if (lParam == WM_RBUTTONUP || lParam == WM_CONTEXTMENU) {
                showContextMenu();
            } else if (lParam == WM_LBUTTONDBLCLK) {
                launchSettingsApp();
            }
            return 0;

        case WM_COMMAND: {
            UINT cmd = LOWORD(wParam);
            if (cmd == kCmdSaveReplay) triggerSaveReplay();
            else if (cmd == kCmdManualRecord) toggleManualRecording();
            else if (cmd == kCmdPauseResume) togglePause();
            else if (cmd == kCmdMicMute) toggleMicMute();
            else if (cmd == kCmdOpenSettings) launchSettingsApp();
            else if (cmd == kCmdOpenFolder) {
                std::error_code ec;
                std::filesystem::create_directories(m_cfg.outputDir, ec);
                ShellExecuteW(nullptr, L"open", m_cfg.outputDir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            } else if (cmd == kCmdExit) {
                DestroyWindow(m_hwnd);
            }
            return 0;
        }

        case WM_IPC_RELOAD: reloadFromDisk(); return 0;
        case WM_IPC_SAVE: triggerSaveReplay(); return 0;
        case WM_IPC_PAUSE: togglePause(); return 0;
        case WM_IPC_REC: toggleManualRecording(); return 0;
        case WM_IPC_MIC: toggleMicMute(); return 0;
        case WM_IPC_QUIT: DestroyWindow(m_hwnd); return 0;

        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(m_hwnd, msg, wParam, lParam);
}

void TrayApp::showContextMenu() {
    auto st = m_engine.status();
    HMENU menu = CreatePopupMenu();

    wchar_t header[160];
    std::swprintf(header, ARRAYSIZE(header), L"ZephyrCap G16: %ux%u@%u %ls (%.0fs / %.0f MB)",
                  st.targetWidth, st.targetHeight, st.targetFps,
                  utf8ToWide(codecToString(st.codec)).c_str(),
                  st.bufferStats.bufferedSeconds,
                  static_cast<double>(st.bufferStats.totalBytes) / (1024.0 * 1024.0));
    AppendMenuW(menu, MF_STRING | MF_DISABLED | MF_GRAYED, 0, header);
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);

    std::wstring saveLabel = L"Save Replay (" + utf8ToWide(m_cfg.hotkeySaveReplay) + L")";
    std::wstring recLabel = (st.manualRecording ? L"Stop Manual Recording (" : L"Start Manual Recording (") +
                            utf8ToWide(m_cfg.hotkeyRecordToggle) + L")";
    std::wstring pauseLabel = (st.paused ? L"Resume Buffering (" : L"Pause Buffering (") +
                              utf8ToWide(m_cfg.hotkeyPause) + L")";
    std::wstring micLabel = (st.micMuted ? L"Unmute Microphone (" : L"Mute Microphone (") +
                            utf8ToWide(m_cfg.hotkeyMicMute) + L")";
    std::wstring settingsLabel = L"Open Settings App (" + utf8ToWide(m_cfg.hotkeyOpenSettings) + L")";

    AppendMenuW(menu, MF_STRING, kCmdSaveReplay, saveLabel.c_str());
    AppendMenuW(menu, MF_STRING, kCmdManualRecord, recLabel.c_str());
    AppendMenuW(menu, MF_STRING, kCmdPauseResume, pauseLabel.c_str());
    AppendMenuW(menu, MF_STRING, kCmdMicMute, micLabel.c_str());
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kCmdOpenSettings, settingsLabel.c_str());
    AppendMenuW(menu, MF_STRING, kCmdOpenFolder, L"Open Clips Folder");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kCmdExit, L"Exit ZephyrCap G16");

    POINT pt{};
    GetCursorPos(&pt);
    SetForegroundWindow(m_hwnd);
    TrackPopupMenu(menu, TPM_RIGHTBUTTON, pt.x, pt.y, 0, m_hwnd, nullptr);
    DestroyMenu(menu);
}

void TrayApp::updateTrayTooltip() {
    if (!m_trayAdded) return;
    auto st = m_engine.status();
    wchar_t tip[128];
    const wchar_t* stateStr = st.manualRecording ? L"REC" : (st.paused ? L"PAUSED" : L"ACTIVE");
    std::swprintf(tip, ARRAYSIZE(tip), L"ZephyrCap G16 [%ls] %ux%u@%ufps",
                  stateStr, st.targetWidth, st.targetHeight, st.targetFps);
    wcsncpy_s(m_nid.szTip, tip, _TRUNCATE);
    m_nid.uFlags = NIF_TIP;
    Shell_NotifyIconW(NIM_MODIFY, &m_nid);
}

void TrayApp::showBalloon(const std::wstring& title, const std::wstring& text, DWORD infoFlags) {
    if (!m_trayAdded) return;
    m_nid.uFlags = NIF_INFO;
    m_nid.dwInfoFlags = infoFlags;
    wcsncpy_s(m_nid.szInfoTitle, title.c_str(), _TRUNCATE);
    wcsncpy_s(m_nid.szInfo, text.c_str(), _TRUNCATE);
    Shell_NotifyIconW(NIM_MODIFY, &m_nid);
}

void TrayApp::triggerSaveReplay() {
    bool started = m_engine.saveReplayAsync([this](bool ok, const std::filesystem::path& path, const std::string& err) {
        if (ok) {
            if (m_cfg.playSaveChime) {
                MessageBeep(MB_OK);
            }
            showBalloon(L"Replay Saved", path.filename().wstring());
        } else {
            showBalloon(L"Replay Save Failed", utf8ToWide(err), NIIF_ERROR);
        }
    });
    if (!started) {
        showBalloon(L"Save In Progress", L"Already flushing previous replay to disk.");
    }
}

void TrayApp::togglePause() {
    bool next = !m_engine.isPaused();
    m_engine.setPaused(next);
    updateTrayTooltip();
    showBalloon(next ? L"Buffering Paused" : L"Buffering Resumed",
                next ? L"Replay buffer paused (0% GPU/CPU)." : L"Replay buffer active.");
}

void TrayApp::toggleManualRecording() {
    std::string err;
    if (m_engine.isManualRecording()) {
        std::filesystem::path savedPath;
        if (m_engine.stopManualRecording(&savedPath, &err)) {
            if (m_cfg.playSaveChime) MessageBeep(MB_OK);
            showBalloon(L"Manual Recording Saved", savedPath.filename().wstring());
        } else {
            showBalloon(L"Recording Stop Failed", utf8ToWide(err), NIIF_ERROR);
        }
    } else {
        if (m_engine.startManualRecording(&err)) {
            showBalloon(L"Manual Recording Started", L"Streaming directly to MP4.");
        } else {
            showBalloon(L"Recording Start Failed", utf8ToWide(err), NIIF_ERROR);
        }
    }
    updateTrayTooltip();
}

void TrayApp::toggleMicMute() {
    bool next = !m_engine.isMicMuted();
    m_engine.setMicMuted(next);
    showBalloon(next ? L"Microphone Muted" : L"Microphone Unmuted",
                next ? L"Mic excluded from replay audio." : L"Mic active in replay audio.");
}

void TrayApp::launchSettingsApp() {
    wchar_t exePath[MAX_PATH]{};
    if (GetModuleFileNameW(nullptr, exePath, MAX_PATH) == 0) return;
    std::filesystem::path dir = std::filesystem::path(exePath).parent_path();
    std::filesystem::path settingsExe = dir / L"ZephyrCapSettings.exe";
    if (!std::filesystem::exists(settingsExe)) {
        // Dev fallback: check ../../settings-app/target/release/ZephyrCapSettings.exe
        auto devPath = dir.parent_path().parent_path() / L"settings-app" / L"target" / L"release" / L"ZephyrCapSettings.exe";
        if (std::filesystem::exists(devPath)) settingsExe = devPath;
    }
    if (std::filesystem::exists(settingsExe)) {
        ShellExecuteW(nullptr, L"open", settingsExe.c_str(), nullptr, settingsExe.parent_path().c_str(), SW_SHOWNORMAL);
    } else {
        showBalloon(L"Settings App Not Found", L"Place ZephyrCapSettings.exe beside ZephyrCap.exe.", NIIF_WARNING);
    }
}

void TrayApp::reloadFromDisk() {
    AppConfig loaded = AppConfig::loadFromFile(m_iniPath);
    m_cfg = loaded;
    m_engine.reloadConfig(m_cfg);
    registerAllHotkeys();
    applyStartupRegistry(m_cfg.startWithWindows);
    updateTrayTooltip();
    Logger::info("TrayApp reloaded config from disk.");
}

std::string TrayApp::handleIpcCommand(const std::string& cmd) {
    if (cmd == "STATUS") {
        return m_engine.status().toJson();
    }
    if (cmd == "RELOAD") {
        PostMessageW(m_hwnd, WM_IPC_RELOAD, 0, 0);
        return "{\"ok\":true,\"action\":\"reload\"}";
    }
    if (cmd == "SAVE") {
        PostMessageW(m_hwnd, WM_IPC_SAVE, 0, 0);
        return "{\"ok\":true,\"action\":\"save\"}";
    }
    if (cmd == "PAUSE") {
        m_engine.setPaused(true);
        updateTrayTooltip();
        return "{\"ok\":true,\"paused\":true}";
    }
    if (cmd == "RESUME") {
        m_engine.setPaused(false);
        updateTrayTooltip();
        return "{\"ok\":true,\"paused\":false}";
    }
    if (cmd == "RECORD_START") {
        if (!m_engine.isManualRecording()) PostMessageW(m_hwnd, WM_IPC_REC, 0, 0);
        return "{\"ok\":true,\"action\":\"record_start\"}";
    }
    if (cmd == "RECORD_STOP") {
        if (m_engine.isManualRecording()) PostMessageW(m_hwnd, WM_IPC_REC, 0, 0);
        return "{\"ok\":true,\"action\":\"record_stop\"}";
    }
    if (cmd == "MIC_MUTE") {
        m_engine.setMicMuted(true);
        return "{\"ok\":true,\"mic_muted\":true}";
    }
    if (cmd == "MIC_UNMUTE") {
        m_engine.setMicMuted(false);
        return "{\"ok\":true,\"mic_muted\":false}";
    }
    if (cmd == "QUIT") {
        PostMessageW(m_hwnd, WM_IPC_QUIT, 0, 0);
        return "{\"ok\":true,\"action\":\"quit\"}";
    }
    return "{\"ok\":false,\"error\":\"unknown command\"}";
}

} // namespace zephyrcap
