// Modified by Polyglot Contributors (2026) from hlwhl/webview_cef (Apache-2.0):
// Zero-CEF Win32 keyboard event translation into ADR 0017 IPC KeyEventMsg.

#pragma once

#include "../common/cef_ipc_protocol.h"

#include <windows.h>

namespace webview_cef {

inline bool IsKeyDown(WPARAM wparam) {
  return (GetKeyState(static_cast<int>(wparam)) & 0x8000) != 0;
}

inline uint32_t GetIpcKeyboardModifiers(WPARAM wparam, LPARAM lparam) {
  uint32_t modifiers = ipc::kEventFlagNone;
  if (IsKeyDown(VK_SHIFT)) modifiers |= ipc::kEventFlagShiftDown;
  if (IsKeyDown(VK_CONTROL)) modifiers |= ipc::kEventFlagControlDown;
  if (IsKeyDown(VK_MENU)) modifiers |= ipc::kEventFlagAltDown;

  // Low bit set from GetKeyState indicates "toggled".
  if (::GetKeyState(VK_NUMLOCK) & 1) modifiers |= ipc::kEventFlagNumLockOn;
  if (::GetKeyState(VK_CAPITAL) & 1) modifiers |= ipc::kEventFlagCapsLockOn;

  switch (wparam) {
    case VK_RETURN:
      if ((lparam >> 16) & KF_EXTENDED) modifiers |= ipc::kEventFlagIsKeyPad;
      break;
    case VK_INSERT:
    case VK_DELETE:
    case VK_HOME:
    case VK_END:
    case VK_PRIOR:
    case VK_NEXT:
    case VK_UP:
    case VK_DOWN:
    case VK_LEFT:
    case VK_RIGHT:
      if (!((lparam >> 16) & KF_EXTENDED)) modifiers |= ipc::kEventFlagIsKeyPad;
      break;
    case VK_NUMLOCK:
    case VK_NUMPAD0:
    case VK_NUMPAD1:
    case VK_NUMPAD2:
    case VK_NUMPAD3:
    case VK_NUMPAD4:
    case VK_NUMPAD5:
    case VK_NUMPAD6:
    case VK_NUMPAD7:
    case VK_NUMPAD8:
    case VK_NUMPAD9:
    case VK_DIVIDE:
    case VK_MULTIPLY:
    case VK_SUBTRACT:
    case VK_ADD:
    case VK_DECIMAL:
    case VK_CLEAR:
      modifiers |= ipc::kEventFlagIsKeyPad;
      break;
    case VK_SHIFT:
      if (IsKeyDown(VK_LSHIFT))
        modifiers |= ipc::kEventFlagIsLeft;
      else if (IsKeyDown(VK_RSHIFT))
        modifiers |= ipc::kEventFlagIsRight;
      break;
    case VK_CONTROL:
      if (IsKeyDown(VK_LCONTROL))
        modifiers |= ipc::kEventFlagIsLeft;
      else if (IsKeyDown(VK_RCONTROL))
        modifiers |= ipc::kEventFlagIsRight;
      break;
    case VK_MENU:
      if (IsKeyDown(VK_LMENU))
        modifiers |= ipc::kEventFlagIsLeft;
      else if (IsKeyDown(VK_RMENU))
        modifiers |= ipc::kEventFlagIsRight;
      break;
    case VK_LWIN:
      modifiers |= ipc::kEventFlagIsLeft;
      break;
    case VK_RWIN:
      modifiers |= ipc::kEventFlagIsRight;
      break;
  }
  return modifiers;
}

inline ipc::KeyEventMsg getIpcKeyEvent(UINT message, WPARAM wparam,
                                       LPARAM lparam) {
  ipc::KeyEventMsg event;
  event.winKeyCode = static_cast<int32_t>(wparam);
  event.nativeKeyCode = static_cast<int32_t>(lparam);
  event.isSystemKey = (message == WM_SYSCHAR || message == WM_SYSKEYDOWN ||
                       message == WM_SYSKEYUP)
                          ? 1
                          : 0;

  if (message == WM_KEYDOWN || message == WM_SYSKEYDOWN) {
    event.type = ipc::kKeyEventRawKeyDown;
  } else if (message == WM_KEYUP || message == WM_SYSKEYUP) {
    event.type = ipc::kKeyEventKeyUp;
  } else {
    event.type = ipc::kKeyEventChar;
  }
  event.modifiers = GetIpcKeyboardModifiers(wparam, lparam);

  // AltGr detection matching Chromium's GetModifiersFromKeyState.
  if (event.type == ipc::kKeyEventChar && IsKeyDown(VK_RMENU)) {
    HKL current_layout = ::GetKeyboardLayout(0);
    SHORT scan_res = ::VkKeyScanExW(static_cast<WCHAR>(wparam), current_layout);
    constexpr SHORT ctrlAlt = (2 | 4);
    if (((scan_res >> 8) & ctrlAlt) == ctrlAlt) {
      event.modifiers &=
          ~(ipc::kEventFlagControlDown | ipc::kEventFlagAltDown);
      event.modifiers |= ipc::kEventFlagAltGrDown;
    }
  }
  return event;
}

}  // namespace webview_cef
