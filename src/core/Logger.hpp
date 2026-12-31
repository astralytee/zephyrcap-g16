#pragma once

#include <filesystem>
#include <string>

namespace zephyrcap {

class Logger {
public:
    static void init(const std::filesystem::path& logPath);
    static void shutdown();

    static void info(const std::string& msg);
    static void warn(const std::string& msg);
    static void error(const std::string& msg);
};

} // namespace zephyrcap
