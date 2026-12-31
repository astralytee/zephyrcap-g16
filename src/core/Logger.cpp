#include "core/Logger.hpp"

#include <Windows.h>

#include <cstdio>
#include <ctime>
#include <fstream>
#include <mutex>

namespace zephyrcap {

namespace {

std::mutex g_logMutex;
std::ofstream g_logFile;
std::filesystem::path g_logPath;
constexpr uintmax_t kMaxLogBytes = 2ull * 1024 * 1024; // 2 MB rotation

void writeLine(const char* level, const std::string& msg) {
    std::lock_guard<std::mutex> lock(g_logMutex);

    SYSTEMTIME st{};
    GetLocalTime(&st);

    char ts[48];
    std::snprintf(ts, sizeof(ts), "%04u-%02u-%02u %02u:%02u:%02u.%03u",
                  st.wYear, st.wMonth, st.wDay,
                  st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);

    std::string line = std::string("[") + ts + "] [" + level + "] " + msg + "\n";

    if (g_logFile.is_open()) {
        g_logFile << line;
        g_logFile.flush();
    }
    OutputDebugStringA(line.c_str());
}

} // namespace

void Logger::init(const std::filesystem::path& logPath) {
    std::lock_guard<std::mutex> lock(g_logMutex);
    g_logPath = logPath;

    std::error_code ec;
    if (logPath.has_parent_path()) {
        std::filesystem::create_directories(logPath.parent_path(), ec);
    }
    if (std::filesystem::exists(logPath, ec) && std::filesystem::file_size(logPath, ec) > kMaxLogBytes) {
        auto oldPath = logPath;
        oldPath += L".old";
        std::filesystem::remove(oldPath, ec);
        std::filesystem::rename(logPath, oldPath, ec);
    }
    g_logFile.open(logPath, std::ios::app);
}

void Logger::shutdown() {
    std::lock_guard<std::mutex> lock(g_logMutex);
    if (g_logFile.is_open()) {
        g_logFile.flush();
        g_logFile.close();
    }
}

void Logger::info(const std::string& msg) { writeLine("INFO", msg); }
void Logger::warn(const std::string& msg) { writeLine("WARN", msg); }
void Logger::error(const std::string& msg) { writeLine("ERROR", msg); }

} // namespace zephyrcap
