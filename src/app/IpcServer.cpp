#include "app/IpcServer.hpp"
#include "core/Logger.hpp"

#include <algorithm>
#include <cctype>
#include <vector>

namespace zephyrcap {

IpcServer::~IpcServer() {
    stop();
}

bool IpcServer::start(CommandHandler handler, const CoreOptimizer* coreOpt) {
    stop();
    m_handler = std::move(handler);
    m_coreOpt = coreOpt;
    m_stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    m_running.store(true, std::memory_order_release);
    m_thread = std::thread(&IpcServer::serverLoop, this);
    return true;
}

void IpcServer::stop() {
    bool wasRunning = m_running.exchange(false, std::memory_order_acq_rel);
    if (m_stopEvent) {
        SetEvent(m_stopEvent);
    }
    if (wasRunning) {
        // Wake up ConnectNamedPipe if waiting
        HANDLE wake = CreateFileW(kIpcPipeName, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (wake != INVALID_HANDLE_VALUE) {
            CloseHandle(wake);
        }
    }
    if (m_thread.joinable()) {
        m_thread.join();
    }
    if (m_stopEvent) {
        CloseHandle(m_stopEvent);
        m_stopEvent = nullptr;
    }
}

void IpcServer::serverLoop() {
    if (m_coreOpt) {
        m_coreOpt->pinThreadToBackgroundCore();
    }
    CoreOptimizer::enableThreadEcoQoS();
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_LOWEST);

    while (m_running.load(std::memory_order_acquire)) {
        HANDLE pipe = CreateNamedPipeW(
            kIpcPipeName,
            PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
            PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
            4,
            16384,
            4096,
            0,
            nullptr);

        if (pipe == INVALID_HANDLE_VALUE) {
            Sleep(200);
            continue;
        }

        OVERLAPPED ov{};
        ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);

        BOOL connected = ConnectNamedPipe(pipe, &ov);
        if (!connected) {
            DWORD err = GetLastError();
            if (err == ERROR_IO_PENDING) {
                HANDLE handles[2] = { m_stopEvent, ov.hEvent };
                DWORD w = WaitForMultipleObjects(2, handles, FALSE, INFINITE);
                if (w == WAIT_OBJECT_0) {
                    CancelIo(pipe);
                    CloseHandle(ov.hEvent);
                    CloseHandle(pipe);
                    break;
                }
                DWORD dummy = 0;
                connected = GetOverlappedResult(pipe, &ov, &dummy, FALSE);
            } else if (err == ERROR_PIPE_CONNECTED) {
                connected = TRUE;
            }
        }
        CloseHandle(ov.hEvent);

        if (connected && m_running.load(std::memory_order_acquire)) {
            char buf[4096]{};
            DWORD readBytes = 0;
            OVERLAPPED rov{};
            rov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
            BOOL rok = ReadFile(pipe, buf, sizeof(buf) - 1, &readBytes, &rov);
            if (!rok && GetLastError() == ERROR_IO_PENDING) {
                if (WaitForSingleObject(rov.hEvent, 1000) == WAIT_OBJECT_0) {
                    rok = GetOverlappedResult(pipe, &rov, &readBytes, FALSE);
                } else {
                    CancelIo(pipe);
                }
            }
            CloseHandle(rov.hEvent);

            if (rok && readBytes > 0) {
                std::string cmd(buf, readBytes);
                while (!cmd.empty() && (cmd.back() == '\r' || cmd.back() == '\n' || cmd.back() == ' ')) {
                    cmd.pop_back();
                }
                std::string resp = m_handler ? m_handler(cmd) : "{\"ok\":false,\"error\":\"no handler\"}";
                resp.push_back('\n');

                OVERLAPPED wov{};
                wov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
                DWORD written = 0;
                BOOL wok = WriteFile(pipe, resp.data(), static_cast<DWORD>(resp.size()), &written, &wov);
                if (!wok && GetLastError() == ERROR_IO_PENDING) {
                    if (WaitForSingleObject(wov.hEvent, 1000) == WAIT_OBJECT_0) {
                        GetOverlappedResult(pipe, &wov, &written, FALSE);
                    } else {
                        CancelIo(pipe);
                    }
                }
                CloseHandle(wov.hEvent);
                FlushFileBuffers(pipe);
            }
        }

        DisconnectNamedPipe(pipe);
        CloseHandle(pipe);
    }
}

bool IpcServer::sendCommand(const std::string& cmd, std::string& outResponse, DWORD timeoutMs) {
    outResponse.clear();
    if (!WaitNamedPipeW(kIpcPipeName, timeoutMs)) {
        return false;
    }

    HANDLE pipe = CreateFileW(
        kIpcPipeName,
        GENERIC_READ | GENERIC_WRITE,
        0,
        nullptr,
        OPEN_EXISTING,
        0,
        nullptr);
    if (pipe == INVALID_HANDLE_VALUE) {
        return false;
    }

    std::string wire = cmd + "\n";
    DWORD written = 0;
    BOOL wok = WriteFile(pipe, wire.data(), static_cast<DWORD>(wire.size()), &written, nullptr);
    if (!wok) {
        CloseHandle(pipe);
        return false;
    }

    char buf[8192];
    DWORD readBytes = 0;
    while (ReadFile(pipe, buf, sizeof(buf), &readBytes, nullptr) && readBytes > 0) {
        outResponse.append(buf, readBytes);
        if (outResponse.find('\n') != std::string::npos) break;
    }

    CloseHandle(pipe);
    while (!outResponse.empty() && (outResponse.back() == '\r' || outResponse.back() == '\n')) {
        outResponse.pop_back();
    }
    return !outResponse.empty();
}

} // namespace zephyrcap
