// Loads the built d3d11.dll by its full path, creates a software (WARP) device through it, and checks that the
// device works and that the mod logged the call. Run: proxy_test <path to the built d3d11.dll>
#include <windows.h>

#include <d3d11.h>

#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>

static int fail(const char* what) {
  std::fprintf(stderr, "FAIL: %s\n", what);
  return 1;
}

int wmain(int argc, wchar_t** argv) {
  if (argc != 2) return fail("usage: proxy_test <d3d11.dll>");
  wchar_t full[MAX_PATH];
  if (!GetFullPathNameW(argv[1], MAX_PATH, full, nullptr)) return fail("bad path");
  std::wstring dll = full;
  std::wstring log = dll.substr(0, dll.find_last_of(L"\\/") + 1) + L"cotw-fsr.log";
  DeleteFileW(log.c_str());

  DWORD ignored = 0;
  const DWORD info_size = GetFileVersionInfoSizeW(dll.c_str(), &ignored);
  if (info_size == 0) return fail("the mod DLL has no version resource");
  std::string info(info_size, '\0');
  if (!GetFileVersionInfoW(dll.c_str(), 0, info_size, info.data())) return fail("the version resource does not read");
  wchar_t* product = nullptr;
  UINT product_len = 0;
  if (!VerQueryValueW(info.data(), L"\\StringFileInfo\\040904B0\\ProductVersion", reinterpret_cast<void**>(&product),
                      &product_len) ||
      std::wstring(product) != L"" COTW_FSR_VERSION)
    return fail("the DLL's product version is not the project version");

  HMODULE mod = LoadLibraryW(dll.c_str());
  if (!mod) return fail("the mod DLL does not load");
  wchar_t loaded[MAX_PATH];
  GetModuleFileNameW(mod, loaded, MAX_PATH);
  if (_wcsicmp(loaded, dll.c_str()) != 0) return fail("a different d3d11.dll was loaded than the one given");

  auto create = reinterpret_cast<PFN_D3D11_CREATE_DEVICE>(GetProcAddress(mod, "D3D11CreateDevice"));
  if (!create) return fail("D3D11CreateDevice is not exported");
  for (const char* name : {"D3D11CreateDeviceAndSwapChain", "D3D11On12CreateDevice"})
    if (!GetProcAddress(mod, name)) return fail(name);

  ID3D11Device* device = nullptr;
  ID3D11DeviceContext* context = nullptr;
  D3D_FEATURE_LEVEL level{};
  HRESULT hr = create(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &device, &level,
                      &context);
  if (FAILED(hr) || !device || !context) return fail("no device through the mod");

  D3D11_TEXTURE2D_DESC desc{64, 64, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT,
                            D3D11_BIND_SHADER_RESOURCE, 0, 0};
  ID3D11Texture2D* tex = nullptr;
  if (FAILED(device->CreateTexture2D(&desc, nullptr, &tex))) return fail("the device cannot make a texture");
  tex->Release();
  context->Release();
  device->Release();

  std::ifstream in(log);
  std::stringstream text;
  text << in.rdbuf();
  if (text.str().find("D3D11CreateDevice driver 5") == std::string::npos) return fail("the call was not logged");
  if (text.str().find("COTW FSR " COTW_FSR_VERSION ", settings: upscaler ") == std::string::npos)
    return fail("the version and settings line was not logged");
  std::printf("ok: device at feature level 0x%x through %ls\n", level, loaded);
  return 0;
}
