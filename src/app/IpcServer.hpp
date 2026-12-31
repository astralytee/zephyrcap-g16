#pragma once

#include "core/CoreOptimizer.hpp"

#include <Windows.h>
#include <atomic>
#include <functional>
#include <string>
#include <thread>

namespace zephyrcap {

constexpr const wchar_t* kIpcPipeName = L"\\\\.\\pipe\\ZephyrCapControl";

class IpcServer {
public:
    using CommandHandler = std::function<std::string(const std::string& cmd)>;

    IpcServer() = default;
    ~IpcServer();

    bool start(CommandHandler handler, const CoreOptimizer* coreOpt = nullptr);
    void stop();

    // Helper client used by `--status` CLI flag
    static bool sendCommand(const std::string& cmd, std::string& outResponse, DWORD timeoutMs = 1500);

private:
    void serverLoop();

    CommandHandler m_handler;
    const CoreOptimizer* m_coreOpt = nullptr;
    std::atomic<bool> m_running{ false };
    HANDLE m_stopEvent = nullptr;
    std::thread m_thread;
};

} // namespace zephyrcap
