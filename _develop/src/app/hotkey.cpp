#include "hotkey.h"

namespace dc {

bool IsModifierOnlyKey(UINT vk) {
    return vk == VK_CONTROL || vk == VK_LCONTROL || vk == VK_RCONTROL ||
           vk == VK_MENU || vk == VK_LMENU || vk == VK_RMENU ||
           vk == VK_SHIFT || vk == VK_LSHIFT || vk == VK_RSHIFT ||
           vk == VK_LWIN || vk == VK_RWIN;
}

void UnregisterAppHotkeys(HWND hwnd) {
    if (!hwnd) return;
    UnregisterHotKey(hwnd, HOTKEY_ID_PRIMARY);
    UnregisterHotKey(hwnd, HOTKEY_ID_SECONDARY);
}

void UnregisterRecordHotkeys(HWND hwnd) {
    if (!hwnd) return;
    UnregisterHotKey(hwnd, HOTKEY_ID_RECORD_PRIMARY);
    UnregisterHotKey(hwnd, HOTKEY_ID_RECORD_SECONDARY);
}

static HotkeyStatus RegisterPair(HWND hwnd, int idPrimary, int idSecondary, UINT modifiers, UINT vk) {
    HotkeyStatus st{};
    if (!hwnd || vk == 0) return st;

    UINT flags = (modifiers & (MOD_CONTROL | MOD_ALT | MOD_SHIFT | MOD_WIN)) | MOD_NOREPEAT;
    st.primaryOk = (RegisterHotKey(hwnd, idPrimary, flags, vk) != FALSE);

    if (vk == VK_OEM_PLUS) {
        st.secondaryRegistered = true;
        st.secondaryOk = (RegisterHotKey(hwnd, idSecondary, flags, VK_ADD) != FALSE);
    } else if (vk == VK_ADD) {
        st.secondaryRegistered = true;
        st.secondaryOk = (RegisterHotKey(hwnd, idSecondary, flags, VK_OEM_PLUS) != FALSE);
    }
    return st;
}

HotkeyStatus RegisterAppHotkeys(HWND hwnd, UINT modifiers, UINT vk) {
    UnregisterAppHotkeys(hwnd);
    return RegisterPair(hwnd, HOTKEY_ID_PRIMARY, HOTKEY_ID_SECONDARY, modifiers, vk);
}

HotkeyStatus RegisterRecordHotkeys(HWND hwnd, UINT modifiers, UINT vk) {
    UnregisterRecordHotkeys(hwnd);
    return RegisterPair(hwnd, HOTKEY_ID_RECORD_PRIMARY, HOTKEY_ID_RECORD_SECONDARY, modifiers, vk);
}

std::wstring FormatVkName(UINT vk) {
    if (vk == VK_OEM_PLUS || vk == VK_ADD) return L"+";
    if (vk == VK_OEM_MINUS || vk == VK_SUBTRACT) return L"-";
    if (vk == VK_MULTIPLY) return L"Num *";
    if (vk == VK_DIVIDE) return L"Num /";
    if (vk == VK_SNAPSHOT) return L"PrintScreen";
    if (vk == VK_SPACE) return L"Space";
    if (vk == VK_TAB) return L"Tab";
    if (vk == VK_RETURN) return L"Enter";
    if (vk == VK_BACK) return L"Backspace";
    if (vk == VK_INSERT) return L"Insert";
    if (vk == VK_DELETE) return L"Delete";
    if (vk == VK_HOME) return L"Home";
    if (vk == VK_END) return L"End";
    if (vk == VK_PRIOR) return L"PageUp";
    if (vk == VK_NEXT) return L"PageDown";
    if (vk == VK_UP) return L"Up";
    if (vk == VK_DOWN) return L"Down";
    if (vk == VK_LEFT) return L"Left";
    if (vk == VK_RIGHT) return L"Right";
    if (vk == VK_OEM_3) return L"`";
    if (vk == VK_OEM_4) return L"[";
    if (vk == VK_OEM_6) return L"]";
    if (vk == VK_OEM_5) return L"\\";
    if (vk == VK_OEM_1) return L";";
    if (vk == VK_OEM_7) return L"'";
    if (vk == VK_OEM_COMMA) return L",";
    if (vk == VK_OEM_PERIOD) return L".";
    if (vk == VK_OEM_2) return L"/";

    if (vk >= '0' && vk <= '9') {
        return std::wstring(1, static_cast<wchar_t>(vk));
    }
    if (vk >= 'A' && vk <= 'Z') {
        return std::wstring(1, static_cast<wchar_t>(vk));
    }
    if (vk >= VK_F1 && vk <= VK_F24) {
        return L"F" + std::to_wstring(vk - VK_F1 + 1);
    }
    if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) {
        return L"Num " + std::to_wstring(vk - VK_NUMPAD0);
    }

    UINT scan = MapVirtualKeyW(vk, MAPVK_VK_TO_VSC);
    wchar_t name[64]{};
    if (scan != 0 && GetKeyNameTextW(static_cast<LONG>(scan << 16), name, 64) > 0) {
        return std::wstring(name);
    }
    return L"Key(" + std::to_wstring(vk) + L")";
}

std::wstring FormatHotkeyDisplay(UINT modifiers, UINT vk) {
    std::wstring out;
    if (modifiers & MOD_CONTROL) out += L"Ctrl + ";
    if (modifiers & MOD_ALT)     out += L"Alt + ";
    if (modifiers & MOD_SHIFT)   out += L"Shift + ";
    if (modifiers & MOD_WIN)     out += L"Win + ";
    if (vk != 0) {
        out += FormatVkName(vk);
    } else if (!out.empty()) {
        out.resize(out.size() - 3);
    }
    return out;
}

} // namespace dc
