#pragma once

#define IDI_APP_ICON 101

// Tray & custom messages
#define WM_APP_TRAY          (WM_APP + 1)
#define WM_APP_SHOW_SETTINGS (WM_APP + 2)
#define WM_APP_START_CAPTURE (WM_APP + 3)
#define WM_APP_QUIT          (WM_APP + 4)
#define WM_APP_UIA_RESULT    (WM_APP + 5)
#define WM_APP_SAVE_DONE     (WM_APP + 6)
#define WM_APP_START_RECORD  (WM_APP + 7)
#define WM_APP_RECORD_DONE   (WM_APP + 8)

// Tray menu IDs
#define IDM_TRAY_CAPTURE     2001
#define IDM_TRAY_OPEN_DIR    2002
#define IDM_TRAY_SETTINGS    2003
#define IDM_TRAY_AUTOSTART   2004
#define IDM_TRAY_EXIT        2005
#define IDM_TRAY_RECORD      2006

// Settings dialog control IDs
#define IDC_EDIT_HOTKEY      3001
#define IDC_BTN_RESET_HOTKEY 3002
#define IDC_EDIT_SAVEDIR     3003
#define IDC_BTN_BROWSE_DIR   3004
#define IDC_BTN_REL_DIR      3005
#define IDC_BTN_OPEN_DIR     3006
#define IDC_COMBO_FORMAT     3007
#define IDC_CHK_SAVE_FILE    3008
#define IDC_CHK_COPY_CLIP    3009
#define IDC_CHK_AUTOSTART    3010
#define IDC_CHK_HDR          3011
#define IDC_CHK_NOTIFY       3012
#define IDC_BTN_CAPTURE_NOW  3013
#define IDC_BTN_SAVE_CFG     3014
#define IDC_BTN_HIDE_TRAY    3015
#define IDC_STATIC_STATUS    3016
#define IDC_CHK_DEEP_UIA     3017
#define IDC_EDIT_REC_HOTKEY  3018
#define IDC_BTN_RESET_REC_HK 3019
#define IDC_COMBO_REC_FPS    3020
#define IDC_CHK_REC_CURSOR   3021
#define IDC_BTN_RECORD_NOW   3022
