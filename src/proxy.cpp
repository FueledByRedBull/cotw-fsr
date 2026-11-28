// The game's d3d11.dll: it exports everything the system's d3d11.dll exports (d3d11.def) and forwards each call
// there. D3D11CreateDevice and D3D11CreateDeviceAndSwapChain also hand the device the game creates to the upscaler
// hooks; the other exports are thunks in proxy_thunks.asm.
#include <windows.h>

#include <d3d11.h>

#include <mutex>
#include <string>

#include "hooks.h"
#include "log.h"

namespace {

HMODULE g_real = nullptr;
std::once_flag g_load_once;

HMODULE real_d3d11() {
  std::call_once(g_load_once, [] {
    wchar_t dir[MAX_PATH];
    UINT n = GetSystemDirectoryW(dir, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) {
      cotw::log::write("cannot find the Windows system folder (error %lu)", GetLastError());
      return;
    }
    std::wstring path = std::wstring(dir, n) + L"\\d3d11.dll";
    g_real = LoadLibraryW(path.c_str());
    if (!g_real) cotw::log::write("cannot load the system d3d11.dll (error %lu)", GetLastError());
  });
  return g_real;
}

template <typename Fn>
Fn real(const char* name) {
  HMODULE m = real_d3d11();
  auto fn = m ? reinterpret_cast<Fn>(GetProcAddress(m, name)) : nullptr;
  if (m && !fn) cotw::log::write("the system d3d11.dll has no %s", name);
  return fn;
}

// The target of a thunk whose export this Windows' d3d11.dll lacks. The caller cleans the stack on x64, so ignoring
// the arguments is safe whatever the signature.
HRESULT WINAPI not_implemented() { return E_NOTIMPL; }

// A caller may leave out the context and fetch it from the device later; the hooks need it now.
void install_hooks(ID3D11Device* device, ID3D11DeviceContext* context) {
  if (context) {
    cotw::hooks::install(device, context);
    return;
  }
  device->GetImmediateContext(&context);
  cotw::hooks::install(device, context);
  if (context) context->Release();
}

}  // namespace

extern "C" {

// Called by a thunk in proxy_thunks.asm on its first call, from any thread. The thunk caches the answer, so the log
// names a missing export once, or once by each thread whose first call races another's.
void* cotw_resolve_thunk(const char* name) {
  HMODULE m = real_d3d11();
  if (void* fn = m ? reinterpret_cast<void*>(GetProcAddress(m, name)) : nullptr) return fn;
  cotw::log::write("d3d11.dll on this system has no %s; calls to it return E_NOTIMPL", name);
  return reinterpret_cast<void*>(&not_implemented);
}

HRESULT WINAPI D3D11CreateDevice(IDXGIAdapter* adapter, D3D_DRIVER_TYPE driver_type, HMODULE software, UINT flags,
                                 const D3D_FEATURE_LEVEL* levels, UINT level_count, UINT sdk_version,
                                 ID3D11Device** device, D3D_FEATURE_LEVEL* level, ID3D11DeviceContext** context) {
  static auto fn = real<PFN_D3D11_CREATE_DEVICE>("D3D11CreateDevice");
  if (!fn) return E_FAIL;
  HRESULT hr = fn(adapter, driver_type, software, flags, levels, level_count, sdk_version, device, level, context);
  cotw::log::write("D3D11CreateDevice driver %d flags 0x%x -> 0x%08lx, feature level 0x%x", driver_type, flags,
                   static_cast<unsigned long>(hr), level ? *level : 0);
  if (SUCCEEDED(hr) && device && *device) install_hooks(*device, context ? *context : nullptr);
  return hr;
}

HRESULT WINAPI D3D11CreateDeviceAndSwapChain(IDXGIAdapter* adapter, D3D_DRIVER_TYPE driver_type, HMODULE software,
                                             UINT flags, const D3D_FEATURE_LEVEL* levels, UINT level_count,
                                             UINT sdk_version, const DXGI_SWAP_CHAIN_DESC* swap_desc,
                                             IDXGISwapChain** swap_chain, ID3D11Device** device,
                                             D3D_FEATURE_LEVEL* level, ID3D11DeviceContext** context) {
  static auto fn = real<PFN_D3D11_CREATE_DEVICE_AND_SWAP_CHAIN>("D3D11CreateDeviceAndSwapChain");
  if (!fn) return E_FAIL;
  HRESULT hr = fn(adapter, driver_type, software, flags, levels, level_count, sdk_version, swap_desc, swap_chain,
                  device, level, context);
  cotw::log::write("D3D11CreateDeviceAndSwapChain driver %d flags 0x%x -> 0x%08lx", driver_type, flags,
                   static_cast<unsigned long>(hr));
  if (SUCCEEDED(hr) && device && *device) install_hooks(*device, context ? *context : nullptr);
  return hr;
}

}  // extern "C"
