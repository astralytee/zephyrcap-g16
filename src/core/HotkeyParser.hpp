#pragma once

#include <Windows.h>
#include <cstdint>
#include <string>

namespace zephyrcap {

struct HotkeyBinding {
    UINT modifiers = 0; // MOD_ALT | MOD_CONTROL | MOD_SHIFT | MOD_WIN
    UINT vk = 0;        // Win32 virtual key code
    bool valid = false;
};

class HotkeyParser {
public:
    static HotkeyBinding parse(const std::string& text);
    static std::string format(const HotkeyBinding& binding);
    static std::string normalize(const std::string& text, const std::string& fallback);
};

} // namespace zephyrcap
