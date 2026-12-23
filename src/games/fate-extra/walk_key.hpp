#pragma once

#include <Windows.h>

#include "./options.hpp"

namespace fate_extra::walk_key {

inline bool IsHeld() {
  int virtual_key = 0;
  switch (static_cast<options::WalkKey>(static_cast<int>(options::walk_key))) {
    case options::WalkKey::OFF:
      return false;
    case options::WalkKey::LEFT_ALT:
      virtual_key = VK_LMENU;
      break;
    case options::WalkKey::CAPS_LOCK:
      virtual_key = VK_CAPITAL;
      break;
    case options::WalkKey::C:
      virtual_key = 'C';
      break;
    case options::WalkKey::X:
      virtual_key = 'X';
      break;
  }
  if ((GetAsyncKeyState(virtual_key) & 0x8000) == 0) return false;
  DWORD process_id = 0;
  GetWindowThreadProcessId(GetForegroundWindow(), &process_id);
  return process_id == GetCurrentProcessId();
}

}  // namespace fate_extra::walk_key
