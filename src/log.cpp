#include "log.h"

#include <windows.h>

#include <share.h>

#include <cstdarg>
#include <cstdio>
#include <mutex>
#include <string>

namespace cotw {

std::wstring module_folder() {
  HMODULE self = nullptr;
  if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                          reinterpret_cast<LPCWSTR>(&module_folder), &self))
    return {};
  wchar_t buf[MAX_PATH];
  const DWORD n = GetModuleFileNameW(self, buf, MAX_PATH);
  if (n == 0 || n == MAX_PATH) return {};
  std::wstring path(buf, n);
  return path.substr(0, path.find_last_of(L"\\/") + 1);
}

}  // namespace cotw

namespace cotw::log {
namespace {

std::mutex g_lock;
FILE* g_file = nullptr;
bool g_tried = false;

// The log cannot report its own path failure: without the module folder the file goes to the game's working folder.
std::wstring log_path() { return module_folder() + L"cotw-fsr.log"; }

}  // namespace

void write(const char* fmt, ...) {
  std::lock_guard guard(g_lock);
  if (!g_tried) {
    g_tried = true;
    g_file = _wfsopen(log_path().c_str(), L"w", _SH_DENYWR);  // readable while the game runs
  }
  if (!g_file) return;
  SYSTEMTIME t;
  GetLocalTime(&t);
  std::fprintf(g_file, "%02u:%02u:%02u.%03u ", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
  va_list args;
  va_start(args, fmt);
  std::vfprintf(g_file, fmt, args);
  va_end(args);
  std::fputc('\n', g_file);
  std::fflush(g_file);
}

}  // namespace cotw::log
