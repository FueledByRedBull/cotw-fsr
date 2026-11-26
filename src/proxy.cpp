// The game's d3d11.dll: it exports only the three entry points listed in d3d11.def (D3D11CreateDevice,
// D3D11CreateDeviceAndSwapChain, D3D11On12CreateDevice), each forwarding to the system's d3d11.dll. The first two
// also hand the device the game creates to the upscaler hooks.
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

}  // namespace

extern "C" {

HRESULT WINAPI D3D11CreateDevice(IDXGIAdapter* adapter, D3D_DRIVER_TYPE driver_type, HMODULE software, UINT flags,
                                 const D3D_FEATURE_LEVEL* levels, UINT level_count, UINT sdk_version,
                                 ID3D11Device** device, D3D_FEATURE_LEVEL* level, ID3D11DeviceContext** context) {
  static auto fn = real<PFN_D3D11_CREATE_DEVICE>("D3D11CreateDevice");
  if (!fn) return E_FAIL;
  HRESULT hr = fn(adapter, driver_type, software, flags, levels, level_count, sdk_version, device, level, context);
  cotw::log::write("D3D11CreateDevice driver %d flags 0x%x -> 0x%08lx, feature level 0x%x", driver_type, flags,
                   static_cast<unsigned long>(hr), level ? *level : 0);
  if (SUCCEEDED(hr) && device && context && *device && *context) cotw::hooks::install(*device, *context);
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
  if (SUCCEEDED(hr) && device && context && *device && *context) cotw::hooks::install(*device, *context);
  return hr;
}

using RealD3D11On12CreateDevice = HRESULT(WINAPI*)(IUnknown*, UINT, const D3D_FEATURE_LEVEL*, UINT, IUnknown* const*,
                                                   UINT, UINT, ID3D11Device**, ID3D11DeviceContext**,
                                                   D3D_FEATURE_LEVEL*);

HRESULT WINAPI D3D11On12CreateDevice(IUnknown* device12, UINT flags, const D3D_FEATURE_LEVEL* levels,
                                     UINT level_count, IUnknown* const* queues, UINT queue_count, UINT node_mask,
                                     ID3D11Device** device, ID3D11DeviceContext** context, D3D_FEATURE_LEVEL* level) {
  static auto fn = real<RealD3D11On12CreateDevice>("D3D11On12CreateDevice");
  if (!fn) return E_FAIL;
  return fn(device12, flags, levels, level_count, queues, queue_count, node_mask, device, context, level);
}

}  // extern "C"
