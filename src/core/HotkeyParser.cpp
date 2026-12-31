#include "core/HotkeyParser.hpp"

#include <algorithm>
#include <cctype>
#include <sstream>
#include <vector>

namespace zephyrcap {

namespace {

std::string trimUpper(std::string s) {
    auto isSp = [](unsigned char c) { return std::isspace(c) != 0; };
    s.erase(s.begin(), std::find_if(s.begin(), s.end(), [&](unsigned char c) { return !isSp(c); }));
    s.erase(std::find_if(s.rbegin(), s.rend(), [&](unsigned char c) { return !isSp(c); }).base(), s.end());
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::toupper(c));
    });
    return s;
}

UINT parseVkToken(const std::string& tok) {
    if (tok.empty()) return 0;

    // Single A-Z or 0-9
    if (tok.size() == 1) {
        char c = tok[0];
        if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) {
            return static_cast<UINT>(c);
        }
    }

    // F1..F24
    if (tok[0] == 'F' && tok.size() >= 2 && tok.size() <= 3) {
        bool allDigits = true;
        for (size_t i = 1; i < tok.size(); ++i) {
            if (!std::isdigit(static_cast<unsigned char>(tok[i]))) {
                allDigits = false;
                break;
            }
        }
        if (allDigits) {
            int num = std::stoi(tok.substr(1));
            if (num >= 1 && num <= 24) {
                return static_cast<UINT>(VK_F1 + (num - 1));
            }
        }
    }

    // Num0..Num9
    if (tok.rfind("NUM", 0) == 0 && tok.size() == 4 && std::isdigit(static_cast<unsigned char>(tok[3]))) {
        return static_cast<UINT>(VK_NUMPAD0 + (tok[3] - '0'));
    }

    if (tok == "INSERT" || tok == "INS") return VK_INSERT;
    if (tok == "DELETE" || tok == "DEL") return VK_DELETE;
    if (tok == "HOME") return VK_HOME;
    if (tok == "END") return VK_END;
    if (tok == "PAGEUP" || tok == "PGUP") return VK_PRIOR;
    if (tok == "PAGEDOWN" || tok == "PGDN") return VK_NEXT;
    if (tok == "PAUSE") return VK_PAUSE;
    if (tok == "PRINTSCREEN" || tok == "PRTSC") return VK_SNAPSHOT;
    if (tok == "SPACE") return VK_SPACE;
    if (tok == "TAB") return VK_TAB;
    if (tok == "BACKSPACE") return VK_BACK;
    if (tok == "ENTER" || tok == "RETURN") return VK_RETURN;
    if (tok == "MINUS") return VK_OEM_MINUS;
    if (tok == "PLUS" || tok == "EQUALS") return VK_OEM_PLUS;
    if (tok == "LBRACKET") return VK_OEM_4;
    if (tok == "RBRACKET") return VK_OEM_6;
    if (tok == "BACKQUOTE" || tok == "GRAVE") return VK_OEM_3;

    return 0;
}

std::string formatVk(UINT vk) {
    if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9')) {
        return std::string(1, static_cast<char>(vk));
    }
    if (vk >= VK_F1 && vk <= VK_F24) {
        return "F" + std::to_string(vk - VK_F1 + 1);
    }
    if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) {
        return "Num" + std::to_string(vk - VK_NUMPAD0);
    }
    switch (vk) {
        case VK_INSERT: return "Insert";
        case VK_DELETE: return "Delete";
        case VK_HOME: return "Home";
        case VK_END: return "End";
        case VK_PRIOR: return "PageUp";
        case VK_NEXT: return "PageDown";
        case VK_PAUSE: return "Pause";
        case VK_SNAPSHOT: return "PrintScreen";
        case VK_SPACE: return "Space";
        case VK_TAB: return "Tab";
        case VK_BACK: return "Backspace";
        case VK_RETURN: return "Enter";
        case VK_OEM_MINUS: return "Minus";
        case VK_OEM_PLUS: return "Equals";
        case VK_OEM_4: return "LBracket";
        case VK_OEM_6: return "RBracket";
        case VK_OEM_3: return "Grave";
        default: return {};
    }
}

} // namespace

HotkeyBinding HotkeyParser::parse(const std::string& text) {
    HotkeyBinding out{};
    if (text.empty()) return out;

    std::stringstream ss(text);
    std::string part;
    while (std::getline(ss, part, '+')) {
        std::string tok = trimUpper(part);
        if (tok.empty()) continue;

        if (tok == "ALT") {
            out.modifiers |= MOD_ALT;
        } else if (tok == "CTRL" || tok == "CONTROL") {
            out.modifiers |= MOD_CONTROL;
        } else if (tok == "SHIFT") {
            out.modifiers |= MOD_SHIFT;
        } else if (tok == "WIN" || tok == "SUPER" || tok == "META") {
            out.modifiers |= MOD_WIN;
        } else {
            UINT vk = parseVkToken(tok);
            if (vk == 0) {
                return HotkeyBinding{};
            }
            out.vk = vk;
        }
    }

    out.valid = (out.vk != 0);
    return out;
}

std::string HotkeyParser::format(const HotkeyBinding& binding) {
    if (!binding.valid || binding.vk == 0) return {};
    std::string res;
    if (binding.modifiers & MOD_CONTROL) res += "Ctrl+";
    if (binding.modifiers & MOD_ALT) res += "Alt+";
    if (binding.modifiers & MOD_SHIFT) res += "Shift+";
    if (binding.modifiers & MOD_WIN) res += "Win+";
    res += formatVk(binding.vk);
    return res;
}

std::string HotkeyParser::normalize(const std::string& text, const std::string& fallback) {
    auto parsed = parse(text);
    if (!parsed.valid) return fallback;
    auto formatted = format(parsed);
    return formatted.empty() ? fallback : formatted;
}

} // namespace zephyrcap
