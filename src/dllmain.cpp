#include <windows.h>
#include <wrl.h>

#include "MCPatches.h"
#include "gui/Options.h"
#include "imgui/ImGuiHooks.h"

#include <cstdio>
#include <fcntl.h>
#include <io.h>
#include <thread>
#include <filesystem>

#include "Global.h"
#include "imgui.h"
#include "imgui_impl_win32.h"
#include "imgui_impl_dx12.h"
#include "MinHook.h"
#include "Version.h"
#include "api/Logger.h"
#include "api/memory/HookAPI.hpp"

void initMCHooks();

DWORD WINAPI init(LPVOID) {
  std::string brdPath = Global::GetBRDRaomingPath();
  if (!brdPath.empty()) {
    std::error_code ec;
    std::filesystem::remove(brdPath + "\\logs.txt", ec);
  }

  Logger::log("BetterRenderDragon %s", BetterRDVersion);
  brd::Options::init();
  brd::Options::load();

  MH_Initialize();
  // GPU patches disabled for 26.71.
  initMCHooks();
  std::this_thread::sleep_for(std::chrono::seconds(1));
  initImGuiHooks();
  return 0;
}

BOOL APIENTRY DllMain(HMODULE hModule, DWORD ul_reason_for_call,
                      LPVOID lpReserved) {
  switch (ul_reason_for_call) {
  case DLL_PROCESS_ATTACH: {
    Global::hModule = hModule;
    DisableThreadLibraryCalls(hModule);
    if (HANDLE thread = CreateThread(nullptr, 0, init, nullptr, 0, nullptr))
      CloseHandle(thread);
    else
      return FALSE;
    break;
  }
  case DLL_THREAD_ATTACH:
  case DLL_THREAD_DETACH:
    break;
  case DLL_PROCESS_DETACH:
    break;
  }
  return TRUE;
}
