// Checks the built d3d11.dll as a stand-in for the system one: it exports every name the system DLL exports, does not
// import d3d11.dll, and its forwarding thunks reach the system DLL. Then loads it by its full path, creates software
// (WARP) devices through it, and checks that the hooks go in also when the caller asks for no context, that the
// device works and that the mod logged the call. Run: proxy_test <path to the built d3d11.dll>
#include <windows.h>

#include <d3d11.h>
#include <d3d11on12.h>
#include <d3d12.h>
#include <dxgi.h>
#include <inspectable.h>
#include <wrl/client.h>

#include <cstdio>
#include <fstream>
#include <map>
#include <sstream>
#include <string>

using Microsoft::WRL::ComPtr;

static int fail(const char* what) {
  std::fprintf(stderr, "FAIL: %s\n", what);
  return 1;
}

using ExportTable = std::map<std::string, unsigned>;

// The system d3d11.dll's exports and ordinals on Windows 11 build 26300, which d3d11.def copies.
static const ExportTable kExpectedExports = {
    {"CreateDirect3D11DeviceFromDXGIDevice", 16},
    {"CreateDirect3D11SurfaceFromDXGISurface", 17},
    {"D3D11CoreCreateDevice", 18},
    {"D3D11CoreCreateLayeredDevice", 19},
    {"D3D11CoreGetLayeredDeviceSize", 20},
    {"D3D11CoreRegisterLayers", 21},
    {"D3D11CreateDevice", 22},
    {"D3D11CreateDeviceAndSwapChain", 23},
    {"D3D11CreateDeviceForD3D12", 1},
    {"D3D11On12CreateDevice", 24},
    {"D3DKMTCloseAdapter", 2},
    {"D3DKMTCreateAllocation", 25},
    {"D3DKMTCreateContext", 26},
    {"D3DKMTCreateDevice", 27},
    {"D3DKMTCreateSynchronizationObject", 28},
    {"D3DKMTDestroyAllocation", 3},
    {"D3DKMTDestroyContext", 4},
    {"D3DKMTDestroyDevice", 5},
    {"D3DKMTDestroySynchronizationObject", 6},
    {"D3DKMTEscape", 29},
    {"D3DKMTGetContextSchedulingPriority", 30},
    {"D3DKMTGetDeviceState", 31},
    {"D3DKMTGetDisplayModeList", 32},
    {"D3DKMTGetMultisampleMethodList", 33},
    {"D3DKMTGetRuntimeData", 34},
    {"D3DKMTGetSharedPrimaryHandle", 35},
    {"D3DKMTLock", 36},
    {"D3DKMTOpenAdapterFromHdc", 37},
    {"D3DKMTOpenResource", 38},
    {"D3DKMTPresent", 7},
    {"D3DKMTQueryAdapterInfo", 8},
    {"D3DKMTQueryAllocationResidency", 39},
    {"D3DKMTQueryResourceInfo", 40},
    {"D3DKMTRender", 41},
    {"D3DKMTSetAllocationPriority", 42},
    {"D3DKMTSetContextSchedulingPriority", 43},
    {"D3DKMTSetDisplayMode", 44},
    {"D3DKMTSetDisplayPrivateDriverFormat", 9},
    {"D3DKMTSetGammaRamp", 45},
    {"D3DKMTSetVidPnSourceOwner", 46},
    {"D3DKMTSignalSynchronizationObject", 10},
    {"D3DKMTUnlock", 11},
    {"D3DKMTWaitForSynchronizationObject", 12},
    {"D3DKMTWaitForVerticalBlankEvent", 47},
    {"D3DPerformance_BeginEvent", 48},
    {"D3DPerformance_EndEvent", 49},
    {"D3DPerformance_GetStatus", 50},
    {"D3DPerformance_SetMarker", 51},
    {"EnableFeatureLevelUpgrade", 13},
    {"OpenAdapter10", 14},
    {"OpenAdapter10_2", 15},
};

// A DLL file mapped as an image, so its RVAs are offsets from `base`. None of its code runs.
struct MappedImage {
  HANDLE file = INVALID_HANDLE_VALUE;
  HANDLE mapping = nullptr;
  const BYTE* base = nullptr;

  explicit MappedImage(const std::wstring& path) {
    file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    mapping = CreateFileMappingW(file, nullptr, PAGE_READONLY | SEC_IMAGE, 0, 0, nullptr);
    if (mapping) base = static_cast<const BYTE*>(MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0));
  }
  ~MappedImage() {
    if (base) UnmapViewOfFile(base);
    if (mapping) CloseHandle(mapping);
    if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
  }
  MappedImage(const MappedImage&) = delete;
  MappedImage& operator=(const MappedImage&) = delete;

  const IMAGE_DATA_DIRECTORY& directory(int which) const {
    auto dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    auto nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    return nt->OptionalHeader.DataDirectory[which];
  }
  template <typename T>
  const T* at(DWORD rva) const {
    return reinterpret_cast<const T*>(base + rva);
  }

  ExportTable exports() const {
    ExportTable table;
    const IMAGE_DATA_DIRECTORY& dir = directory(IMAGE_DIRECTORY_ENTRY_EXPORT);
    if (!dir.VirtualAddress) return table;
    auto ed = at<IMAGE_EXPORT_DIRECTORY>(dir.VirtualAddress);
    auto names = at<DWORD>(ed->AddressOfNames);
    auto indices = at<WORD>(ed->AddressOfNameOrdinals);
    for (DWORD i = 0; i < ed->NumberOfNames; ++i)
      table[at<char>(names[i])] = ed->Base + indices[i];
    return table;
  }

  bool imports(const char* dll) const {
    const IMAGE_DATA_DIRECTORY& dir = directory(IMAGE_DIRECTORY_ENTRY_IMPORT);
    if (dir.VirtualAddress)
      for (auto d = at<IMAGE_IMPORT_DESCRIPTOR>(dir.VirtualAddress); d->Name; ++d)
        if (_stricmp(at<char>(d->Name), dll) == 0) return true;
    const IMAGE_DATA_DIRECTORY& delay = directory(IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT);
    if (delay.VirtualAddress)
      for (auto d = at<IMAGE_DELAYLOAD_DESCRIPTOR>(delay.VirtualAddress); d->DllNameRVA; ++d)
        if (_stricmp(at<char>(d->DllNameRVA), dll) == 0) return true;
    return false;
  }
};

// The mod's exports match the expected table and cover every system export; ordinals that differ from this
// Windows' are only printed, since other Windows versions number them differently.
static int check_exports(const std::wstring& dll, const std::wstring& system_dll) {
  MappedImage mod(dll), sys(system_dll);
  if (!mod.base) return fail("the mod DLL does not map as an image");
  if (!sys.base) return fail("the system d3d11.dll does not map as an image");
  const ExportTable mine = mod.exports(), theirs = sys.exports();
  for (const auto& [name, ordinal] : theirs) {
    auto it = mine.find(name);
    if (it == mine.end()) {
      std::fprintf(stderr, "missing export: %s\n", name.c_str());
      return fail("the mod does not export every name the system d3d11.dll exports");
    }
    if (it->second != ordinal)
      std::printf("note: %s is ordinal %u in the system d3d11.dll, %u in the mod\n", name.c_str(), ordinal, it->second);
  }
  if (mine != kExpectedExports) return fail("the mod's export names and ordinals are not the expected table");
  if (mod.imports("d3d11.dll")) return fail("the mod imports from d3d11.dll, which would bind to itself");
  return 0;
}

// The device's CreatePixelShader slot points into the mod once the hooks are in.
static bool hooked(ID3D11Device* device, HMODULE mod) {
  constexpr int kCreatePixelShader = 15;
  auto slot = reinterpret_cast<const BYTE*>((*reinterpret_cast<void***>(device))[kCreatePixelShader]);
  auto base = reinterpret_cast<const BYTE*>(mod);
  auto dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
  auto nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
  return slot >= base && slot < base + nt->OptionalHeader.SizeOfImage;
}

static int check_on12(HMODULE mod) {
  ComPtr<ID3D12Device> device12;
  if (FAILED(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device12)))) {
    std::printf("skipped D3D11On12CreateDevice: no DirectX 12 graphics card\n");
    return 0;
  }
  D3D12_COMMAND_QUEUE_DESC queue_desc{};
  queue_desc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
  ComPtr<ID3D12CommandQueue> queue;
  if (FAILED(device12->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue)))) return fail("no D3D12 command queue");
  auto on12 = reinterpret_cast<PFN_D3D11ON12_CREATE_DEVICE>(GetProcAddress(mod, "D3D11On12CreateDevice"));
  if (!on12) return fail("D3D11On12CreateDevice is not exported");
  // The first call resolves the thunk's target, the second jumps through the cached one.
  for (int call = 0; call < 2; ++call) {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    D3D_FEATURE_LEVEL level{};
    IUnknown* queues[] = {queue.Get()};
    HRESULT hr = on12(device12.Get(), 0, nullptr, 0, queues, 1, 0, &device, &context, &level);
    if (FAILED(hr) || !device || !context || level < D3D_FEATURE_LEVEL_11_0)
      return fail("D3D11On12CreateDevice through the mod gave no device, context and feature level");
    D3D11_TEXTURE2D_DESC desc{16, 16, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT,
                              D3D11_BIND_SHADER_RESOURCE, 0, 0};
    ComPtr<ID3D11Texture2D> tex;
    if (FAILED(device->CreateTexture2D(&desc, nullptr, &tex))) return fail("the 11-on-12 device cannot make a texture");
    context->Flush();
  }
  return 0;
}

int wmain(int argc, wchar_t** argv) {
  if (argc != 2) return fail("usage: proxy_test <d3d11.dll>");
  wchar_t full[MAX_PATH];
  if (!GetFullPathNameW(argv[1], MAX_PATH, full, nullptr)) return fail("bad path");
  std::wstring dll = full;
  std::wstring log = dll.substr(0, dll.find_last_of(L"\\/") + 1) + L"cotw-fsr.log";
  DeleteFileW(log.c_str());
  wchar_t sysdir[MAX_PATH];
  UINT sysdir_len = GetSystemDirectoryW(sysdir, MAX_PATH);
  if (sysdir_len == 0 || sysdir_len >= MAX_PATH) return fail("no Windows system folder");
  const std::wstring system_dll = std::wstring(sysdir, sysdir_len) + L"\\d3d11.dll";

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

  if (int r = check_exports(dll, system_dll)) return r;

  HMODULE mod = LoadLibraryW(dll.c_str());
  if (!mod) return fail("the mod DLL does not load");
  wchar_t loaded[MAX_PATH];
  GetModuleFileNameW(mod, loaded, MAX_PATH);
  if (_wcsicmp(loaded, dll.c_str()) != 0) return fail("a different d3d11.dll was loaded than the one given");
  HMODULE sys = LoadLibraryW(system_dll.c_str());
  if (!sys || sys == mod) return fail("the system d3d11.dll does not load beside the mod");

  auto create = reinterpret_cast<PFN_D3D11_CREATE_DEVICE>(GetProcAddress(mod, "D3D11CreateDevice"));
  if (!create) return fail("D3D11CreateDevice is not exported");
  if (!GetProcAddress(mod, "D3D11CreateDeviceAndSwapChain")) return fail("D3D11CreateDeviceAndSwapChain");

  // First in the process: the hooks patch a kind of device's function table once, so a device made earlier would
  // leave this one's table hooked already.
  {
    ComPtr<ID3D11Device> device;
    HRESULT hr = create(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr,
                        nullptr);
    if (FAILED(hr) || !device) return fail("no device through the mod without a context");
    if (!hooked(device.Get(), mod)) return fail("the hooks did not go in for a device created without a context");
  }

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

  // Undocumented; the system DLL's code takes a device context in rcx and accepts null.
  using GetStatusFn = int(WINAPI*)(IUnknown*);
  auto status_mod = reinterpret_cast<GetStatusFn>(GetProcAddress(mod, "D3DPerformance_GetStatus"));
  auto status_sys = reinterpret_cast<GetStatusFn>(GetProcAddress(sys, "D3DPerformance_GetStatus"));
  if (!status_mod || !status_sys) return fail("D3DPerformance_GetStatus is not exported");
  for (IUnknown* object : {static_cast<IUnknown*>(context), static_cast<IUnknown*>(nullptr)})
    if (status_mod(object) != status_sys(object))
      return fail("D3DPerformance_GetStatus through the mod differs from the system's");

  using FromDxgiFn = HRESULT(WINAPI*)(IDXGIDevice*, IInspectable**);
  auto from_dxgi_mod = reinterpret_cast<FromDxgiFn>(GetProcAddress(mod, "CreateDirect3D11DeviceFromDXGIDevice"));
  auto from_dxgi_sys = reinterpret_cast<FromDxgiFn>(GetProcAddress(sys, "CreateDirect3D11DeviceFromDXGIDevice"));
  if (!from_dxgi_mod || !from_dxgi_sys) return fail("CreateDirect3D11DeviceFromDXGIDevice is not exported");
  ComPtr<IDXGIDevice> dxgi;
  if (FAILED(device->QueryInterface(IID_PPV_ARGS(&dxgi)))) return fail("the device has no IDXGIDevice");
  ComPtr<IInspectable> winrt_mod, winrt_sys;
  HRESULT hr_mod = from_dxgi_mod(dxgi.Get(), &winrt_mod);
  HRESULT hr_sys = from_dxgi_sys(dxgi.Get(), &winrt_sys);
  if (hr_mod != hr_sys || FAILED(hr_mod) || !winrt_mod)
    return fail("CreateDirect3D11DeviceFromDXGIDevice through the mod differs from the system's");
  winrt_mod.Reset();
  winrt_sys.Reset();
  dxgi.Reset();

  context->Release();
  device->Release();

  if (int r = check_on12(mod)) return r;

  std::ifstream in(log);
  std::stringstream text;
  text << in.rdbuf();
  if (text.str().find("D3D11CreateDevice driver 5") == std::string::npos) return fail("the call was not logged");
  if (text.str().find("COTW FSR " COTW_FSR_VERSION ", settings: upscaler ") == std::string::npos)
    return fail("the version and settings line was not logged");
  std::printf("ok: device at feature level 0x%x through %ls\n", level, loaded);
  return 0;
}
