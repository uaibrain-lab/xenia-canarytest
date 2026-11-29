/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2020 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include <winapifamily.h>

#if WINAPI_FAMILY_PARTITION(WINAPI_PARTITION_DESKTOP)
#include <map>
#include "xenia/base/platform_win.h"
#else
#include "xenia/base/logging.h"
#endif
#include "xenia/base/string.h"
#include "xenia/base/system.h"

namespace xe {

#if WINAPI_FAMILY_PARTITION(WINAPI_PARTITION_DESKTOP)
void LaunchWebBrowser(const std::string_view url) {
  auto wide_url = xe::to_utf16(url);
  ShellExecuteW(nullptr, L"open", reinterpret_cast<LPCWSTR>(wide_url.c_str()),
                nullptr, nullptr, SW_SHOWNORMAL);
}

void LaunchFileExplorer(const std::filesystem::path& url) {
  ShellExecuteW(nullptr, L"explore", url.c_str(), nullptr, nullptr,
                SW_SHOWNORMAL);
}

void ShowSimpleMessageBox(SimpleMessageBoxType type,
                          const std::string_view message) {
  const wchar_t* title;
  std::u16string wide_message = xe::to_utf16(message);
  DWORD type_flags = MB_OK | MB_APPLMODAL | MB_SETFOREGROUND;
  switch (type) {
    default:
    case SimpleMessageBoxType::Help:
      title = L"Xenia Help";
      type_flags |= MB_ICONINFORMATION;
      break;
    case SimpleMessageBoxType::Warning:
      title = L"Xenia Warning";
      type_flags |= MB_ICONWARNING;
      break;
    case SimpleMessageBoxType::Error:
      title = L"Xenia Error";
      type_flags |= MB_ICONERROR;
      break;
  }
  MessageBoxW(nullptr, reinterpret_cast<LPCWSTR>(wide_message.c_str()), title,
              type_flags);
}

static std::map<const uint32_t, DWORD> xeniaToWindowsPriorityClassMapping = {
    {0, NORMAL_PRIORITY_CLASS},
    {1, ABOVE_NORMAL_PRIORITY_CLASS},
    {2, HIGH_PRIORITY_CLASS},
    {3, REALTIME_PRIORITY_CLASS}};

bool SetProcessPriorityClass(const uint32_t priority_class) {
  if (!xeniaToWindowsPriorityClassMapping.count(priority_class)) {
    return false;
  }

  return SetPriorityClass(GetCurrentProcess(),
                          xeniaToWindowsPriorityClassMapping[priority_class]);
}

bool IsUseNexusForGameBarEnabled() {
  constexpr LPCWSTR reg_path = L"SOFTWARE\\Microsoft\\GameBar";
  constexpr LPCWSTR key = L"UseNexusForGameBarEnabled";

  DWORD value = 0;
  DWORD dataSize = sizeof(value);

  RegGetValue(HKEY_CURRENT_USER, reg_path, key, RRF_RT_DWORD, nullptr, &value,
              &dataSize);

  return static_cast<bool>(value);
}

#else
// The embedded engine must not open a desktop shell, create a modal HWND,
// or change the host process's scheduling and registry settings.
void LaunchWebBrowser(const std::string_view url) {
  XELOGW("Embedded Xenia: external browser request unavailable: {}", url);
}

void LaunchFileExplorer(const std::filesystem::path& path) {
  XELOGW("Embedded Xenia: external file explorer unavailable: {}", path);
}

void ShowSimpleMessageBox(SimpleMessageBoxType type,
                          const std::string_view message) {
  // A synchronous desktop dialog cannot own the borrowed CoreWindow.
  // Keep the diagnostic visible in the engine log instead of blocking it.
  switch (type) {
    case SimpleMessageBoxType::Error:
      XELOGE("Embedded Xenia: {}", message);
      break;
    case SimpleMessageBoxType::Warning:
      XELOGW("Embedded Xenia: {}", message);
      break;
    default:
      XELOGI("Embedded Xenia: {}", message);
      break;
  }
}

bool SetProcessPriorityClass(const uint32_t priority_class) {
  XELOGW("Embedded Xenia: host priority change unavailable: {}",
         priority_class);
  return false;
}

bool IsUseNexusForGameBarEnabled() {
  // The desktop Game Bar registry setting is not applicable to Xbox UWP.
  return false;
}
#endif  // WINAPI_FAMILY_PARTITION(WINAPI_PARTITION_DESKTOP)

}  // namespace xe
