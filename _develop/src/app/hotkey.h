#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <string>

namespace dc {

constexpr int HOTKEY_ID_PRIMARY          = 1;
constexpr int HOTKEY_ID_SECONDARY        = 2; // Paired numpad '+' / main '=' when '+' is selected
constexpr int HOTKEY_ID_RECORD_PRIMARY   = 3;
constexpr int HOTKEY_ID_RECORD_SECONDARY = 4;

struct HotkeyStatus {
    bool primaryOk = false;
    bool secondaryRegistered = false;
    bool secondaryOk = false;
};

HotkeyStatus RegisterAppHotkeys(HWND hwnd, UINT modifiers, UINT vk);
void UnregisterAppHotkeys(HWND hwnd);

HotkeyStatus RegisterRecordHotkeys(HWND hwnd, UINT modifiers, UINT vk);
void UnregisterRecordHotkeys(HWND hwnd);

std::wstring FormatHotkeyDisplay(UINT modifiers, UINT vk);
bool IsModifierOnlyKey(UINT vk);

} // namespace dc
