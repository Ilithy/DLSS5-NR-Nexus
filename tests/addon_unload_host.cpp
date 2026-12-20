/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */

#include <windows.h>

namespace {
void (*unload)() = nullptr;
}

extern "C" __declspec(dllexport) void OnHostExit(void (*callback)()) {
  unload = callback;
}

// The host can call AddonUninit before the add-on gets DLL_PROCESS_DETACH.
BOOL WINAPI DllMain(HINSTANCE, DWORD reason, LPVOID reserved) {
  if (reason == DLL_PROCESS_DETACH && reserved != nullptr && unload != nullptr) unload();
  return TRUE;
}
