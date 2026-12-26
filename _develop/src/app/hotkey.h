#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <string>

namespace dc {

constexpr int HOTKEY_ID_PRIMARY = 1;
constexpr int HOTKEY_ID_SECONDARY = 2; // Paired numpad '+' / main '=' when '+' is selected

struct HotkeyStatus {
    bool primaryOk = false;
    bool secondaryRegistered = false;
    bool secondaryOk = false;
};

HotkeyStatus RegisterAppHotkeys(HWND hwnd, UINT modifiers, UINT vk);
void UnregisterAppHotkeys(HWND hwnd);

std::wstring FormatHotkeyDisplay(UINT modifiers, UINT vk);
bool IsModifierOnlyKey(UINT vk);

} // namespace dc
