#include "upscaler.h"

#include <windows.h>

#include <d3d11_4.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <wrl/client.h>

#include <cstdio>
#include <string_view>
#include <utility>
#include <vector>

#include "depth_copy_cs.h"
#include "dx12/ffx_api_dx12.h"
#include "ffx_api.h"
#include "ffx_api_loader.h"
#include "ffx_upscale.h"
#include "log.h"

namespace cotw {
namespace {

using Microsoft::WRL::ComPtr;

constexpr wchar_t kLoaderDll[] = L"amd_fidelityfx_loader_dx12.dll";
constexpr unsigned kAllocators = 3;
constexpr unsigned kSpans = 8;  // D3D11 timestamp sets in flight; a set still unread is skipped, never waited on

std::string failed(const char* what, long code) {
  char buf[256];
  std::snprintf(buf, sizeof buf, "%s failed (0x%08lX)", what, static_cast<unsigned long>(code));
  return buf;
}

void on_ffx_message(uint32_t type, const wchar_t* message) {
  log::write("FSR %s: %ls", type == FFX_API_MESSAGE_TYPE_ERROR ? "error" : "warning", message);
}

// The 2D texture behind a view, if it is at least w x h and its format lies in [lo, hi] (one typeless group).
ComPtr<ID3D11Texture2D> texture_of(ID3D11View* view, unsigned w, unsigned h, DXGI_FORMAT lo, DXGI_FORMAT hi) {
  ComPtr<ID3D11Resource> res;
  view->GetResource(&res);
  ComPtr<ID3D11Texture2D> tex;
  if (!res || FAILED(res.As(&tex))) return nullptr;
  D3D11_TEXTURE2D_DESC d;
  tex->GetDesc(&d);
  if (d.Width < w || d.Height < h || d.Format < lo || d.Format > hi) return nullptr;
  return tex;
}

struct SharedTexture {
  ComPtr<ID3D12Resource> d3d12;
  ComPtr<ID3D11Texture2D> d3d11;
};

}  // namespace

struct Upscaler::Impl {
  ComPtr<ID3D11Device1> dev11;
  ComPtr<ID3D11DeviceContext4> ctx4;
  ComPtr<ID3D11Fence> fence11;
  ComPtr<ID3D11ComputeShader> depth_cs;
  ComPtr<ID3D11UnorderedAccessView> depth_uav;

  ComPtr<ID3D12Device> dev12;
  ComPtr<ID3D12CommandQueue> queue;
  ComPtr<ID3D12CommandAllocator> allocators[kAllocators];
  UINT64 allocator_done[kAllocators] = {};  // fence value at which each allocator's last list has finished
  unsigned next_allocator = 0;
  ComPtr<ID3D12GraphicsCommandList> list;
  ComPtr<ID3D12Fence> fence12;
  HANDLE fence_event = nullptr;
  UINT64 fence_value = 0;  // last value signalled by either device
  UINT64 queue_done = 0;   // last value signalled by the D3D12 queue
  bool lost = false;       // a submitted list has no fence value: nothing more can be recorded safely

  // Two GPU timestamps per allocator around the FSR work, read once that allocator's list has finished.
  ComPtr<ID3D12QueryHeap> timestamps;
  ComPtr<ID3D12Resource> timestamp_readback;
  UINT64 timestamp_hz = 0;  // 0: no GPU timing on this card
  bool timed[kAllocators] = {};
  double gpu_ms = 0.0;
  unsigned gpu_frames = 0;

  // On the game's GPU timeline, from the colour copy to the copy back: FSR plus the hand-over between the devices.
  struct Span {
    ComPtr<ID3D11Query> disjoint, begin, end;
    bool pending = false;
  };
  Span spans[kSpans];
  unsigned next_span = 0;
  bool span_timing = false;
  double span_ms = 0.0;
  unsigned span_frames = 0;

  HMODULE loader = nullptr;
  ffxFunctions ffx{};
  bool override_version = false;
  uint64_t version_id = 0;
  ffxContext context = nullptr;
  std::string name;  // set when the first context is made
  std::wstring adapter_name;

  unsigned render_w = 0, render_h = 0, display_w = 0, display_h = 0;
  SharedTexture color, depth, motion, output;

  bool logged_failure = false;

  ~Impl() {
    wait_idle();
    if (context) ffx.DestroyContext(&context, nullptr);
    if (fence_event) CloseHandle(fence_event);
    if (loader) FreeLibrary(loader);
  }

  bool fail(std::string& why, std::string msg) {
    why = std::move(msg);
    if (!logged_failure) {
      logged_failure = true;
      log::write("upscaler: %s", why.c_str());
    }
    return false;
  }

  bool wait_for(UINT64 value) {
    if (fence12->GetCompletedValue() >= value) return true;
    if (FAILED(fence12->SetEventOnCompletion(value, fence_event))) return false;
    return WaitForSingleObject(fence_event, INFINITE) == WAIT_OBJECT_0;
  }

  void wait_idle() {
    if (fence12 && fence_event) wait_for(queue_done);
  }

  // Adds the FSR GPU time of every allocator whose list has finished. Never waits.
  void collect_timestamps() {
    if (!timestamp_hz) return;
    const UINT64 done = fence12->GetCompletedValue();
    for (unsigned slot = 0; slot < kAllocators; ++slot) {
      if (!timed[slot] || allocator_done[slot] > done) continue;
      timed[slot] = false;
      const D3D12_RANGE read{slot * 2 * sizeof(UINT64), (slot + 1) * 2 * sizeof(UINT64)};
      void* mapped = nullptr;
      if (FAILED(timestamp_readback->Map(0, &read, &mapped))) continue;
      const UINT64* t = static_cast<const UINT64*>(mapped) + slot * 2;
      if (t[1] > t[0]) {
        gpu_ms += static_cast<double>(t[1] - t[0]) * 1000.0 / static_cast<double>(timestamp_hz);
        ++gpu_frames;
      }
      const D3D12_RANGE written{0, 0};
      timestamp_readback->Unmap(0, &written);
    }
  }

  // Runs the recorded list on D3D12 once the game's device has copied the colour in, and makes the game's device wait
  // for it before copying the result back. GPU waits only.
  bool hand_over(ID3D11DeviceContext* ctx, std::string& why) {
    HRESULT hr = ctx4->Signal(fence11.Get(), ++fence_value);
    if (FAILED(hr)) return fail(why, failed("ID3D11DeviceContext4::Signal", hr));
    ctx->Flush();
    hr = queue->Wait(fence12.Get(), fence_value);
    if (FAILED(hr)) return fail(why, failed("ID3D12CommandQueue::Wait", hr));
    ID3D12CommandList* lists[] = {list.Get()};
    queue->ExecuteCommandLists(1, lists);
    hr = queue->Signal(fence12.Get(), ++fence_value);
    if (FAILED(hr)) {
      // The list may still run, with no fence value to wait for before its allocator is reused.
      lost = true;
      return fail(why, failed("ID3D12CommandQueue::Signal", hr));
    }
    queue_done = fence_value;
    allocator_done[next_allocator] = fence_value;
    timed[next_allocator] = timestamp_hz != 0;
    next_allocator = (next_allocator + 1) % kAllocators;
    hr = ctx4->Wait(fence11.Get(), fence_value);
    if (FAILED(hr)) return fail(why, failed("ID3D11DeviceContext4::Wait", hr));
    return true;
  }

  // Adds every finished span. Never flushes or waits.
  void collect_spans() {
    for (Span& s : spans) {
      if (!s.pending) continue;
      D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj{};
      UINT64 t0 = 0, t1 = 0;
      const UINT flags = D3D11_ASYNC_GETDATA_DONOTFLUSH;
      if (ctx4->GetData(s.disjoint.Get(), &dj, sizeof dj, flags) != S_OK ||
          ctx4->GetData(s.begin.Get(), &t0, sizeof t0, flags) != S_OK ||
          ctx4->GetData(s.end.Get(), &t1, sizeof t1, flags) != S_OK)
        continue;
      s.pending = false;
      if (dj.Disjoint || dj.Frequency == 0 || t1 <= t0) continue;
      span_ms += static_cast<double>(t1 - t0) * 1000.0 / static_cast<double>(dj.Frequency);
      ++span_frames;
    }
  }

  void make_spans() {
    D3D11_QUERY_DESC dj{D3D11_QUERY_TIMESTAMP_DISJOINT, 0}, ts{D3D11_QUERY_TIMESTAMP, 0};
    HRESULT hr = S_OK;
    for (Span& s : spans) {
      if (SUCCEEDED(hr)) hr = dev11->CreateQuery(&dj, &s.disjoint);
      if (SUCCEEDED(hr)) hr = dev11->CreateQuery(&ts, &s.begin);
      if (SUCCEEDED(hr)) hr = dev11->CreateQuery(&ts, &s.end);
    }
    span_timing = SUCCEEDED(hr);
    if (!span_timing) log::write("upscaler: no timing on the game's device (%s)", failed("CreateQuery", hr).c_str());
  }

  // GPU timing is only for the log, so a card without it still upscales.
  void make_timestamps() {
    UINT64 hz = 0;
    HRESULT hr = queue->GetTimestampFrequency(&hz);
    D3D12_QUERY_HEAP_DESC qd{};
    qd.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
    qd.Count = 2 * kAllocators;
    if (SUCCEEDED(hr)) hr = dev12->CreateQueryHeap(&qd, IID_PPV_ARGS(&timestamps));
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_READBACK;
    D3D12_RESOURCE_DESC d{};
    d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    d.Width = 2 * kAllocators * sizeof(UINT64);
    d.Height = 1;
    d.DepthOrArraySize = 1;
    d.MipLevels = 1;
    d.SampleDesc.Count = 1;
    d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    if (SUCCEEDED(hr))
      hr = dev12->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                          IID_PPV_ARGS(&timestamp_readback));
    if (FAILED(hr) || hz == 0) {
      log::write("upscaler: no GPU timing on this card (%s)", failed("timestamp queries", hr).c_str());
      timestamps.Reset();
      timestamp_readback.Reset();
      return;
    }
    timestamp_hz = hz;
  }

  bool create_context(unsigned rw, unsigned rh, unsigned dw, unsigned dh, ffxContext& out, std::string& why) {
    ffxCreateContextDescUpscale desc{};
    desc.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE;
    desc.flags = FFX_UPSCALE_ENABLE_DEPTH_INVERTED | FFX_UPSCALE_ENABLE_NON_LINEAR_COLORSPACE;
    desc.maxRenderSize = {rw, rh};
    desc.maxUpscaleSize = {dw, dh};
    desc.fpMessage = &on_ffx_message;
    ffxCreateContextDescUpscaleVersion version{};
    version.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE_VERSION;
    version.version = FFX_UPSCALER_VERSION;
    ffxCreateBackendDX12Desc backend{};
    backend.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12;
    backend.device = dev12.Get();
    ffxOverrideVersion pick{};
    pick.header.type = FFX_API_DESC_TYPE_OVERRIDE_VERSION;
    pick.versionId = version_id;
    desc.header.pNext = &version.header;
    version.header.pNext = &backend.header;
    if (override_version) backend.header.pNext = &pick.header;
    out = nullptr;
    ffxReturnCode_t rc = ffx.CreateContext(&out, &desc.header, nullptr);
    if (rc != FFX_API_RETURN_OK) {
      out = nullptr;
      why = failed("ffxCreateContext", static_cast<long>(rc));
      return false;
    }
    if (name.empty()) {
      ffxQueryGetProviderVersion pv{};
      pv.header.type = FFX_API_QUERY_DESC_TYPE_GET_PROVIDER_VERSION;
      rc = ffx.Query(&out, &pv.header);
      if (rc == FFX_API_RETURN_OK && pv.versionName) {
        name = std::string("FSR ") + pv.versionName;
      } else {
        name = "FSR (version unknown)";
        log::write("upscaler: %s", failed("ffxQuery (provider version)", static_cast<long>(rc)).c_str());
      }
      log::write("upscaler: %s on %ls", name.c_str(), adapter_name.c_str());
    }
    return true;
  }

  // Also waits when there is no context, since the caller is about to replace textures the GPU may still use.
  void destroy_context() {
    wait_idle();
    if (!context) return;
    ffx.DestroyContext(&context, nullptr);
    context = nullptr;
  }

  bool make_shared(DXGI_FORMAT format, unsigned w, unsigned h, bool uav, SharedTexture& out, std::string& why) {
    out = {};
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC d{};
    d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    d.Width = w;
    d.Height = h;
    d.DepthOrArraySize = 1;
    d.MipLevels = 1;
    d.Format = format;
    d.SampleDesc.Count = 1;
    d.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    // OpenSharedResource1 returns E_INVALIDARG (RX 7800 XT) unless the texture has both of these.
    d.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET | D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS |
              (uav ? D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS : D3D12_RESOURCE_FLAG_NONE);
    HRESULT hr = dev12->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_SHARED, &d, D3D12_RESOURCE_STATE_COMMON,
                                                nullptr, IID_PPV_ARGS(&out.d3d12));
    if (FAILED(hr)) return fail(why, failed("CreateCommittedResource (shared texture)", hr));
    HANDLE handle = nullptr;
    hr = dev12->CreateSharedHandle(out.d3d12.Get(), nullptr, GENERIC_ALL, nullptr, &handle);
    if (FAILED(hr)) return fail(why, failed("CreateSharedHandle (texture)", hr));
    hr = dev11->OpenSharedResource1(handle, IID_PPV_ARGS(&out.d3d11));
    CloseHandle(handle);
    if (FAILED(hr)) return fail(why, failed("OpenSharedResource1", hr));
    return true;
  }

  // Render-size textures. A new size drops the context so the next upscale makes a fresh one and resets history.
  bool ensure_render_size(unsigned w, unsigned h, std::string& why) {
    if (w == 0 || h == 0) return fail(why, "render size is zero");
    if (w == render_w && h == render_h && color.d3d11) return true;
    destroy_context();
    depth_uav.Reset();
    render_w = render_h = 0;
    if (!make_shared(DXGI_FORMAT_R8G8B8A8_UNORM, w, h, false, color, why) ||
        !make_shared(DXGI_FORMAT_R32_FLOAT, w, h, true, depth, why) ||
        !make_shared(DXGI_FORMAT_R16G16_FLOAT, w, h, false, motion, why))
      return false;
    D3D11_UNORDERED_ACCESS_VIEW_DESC u{};
    u.Format = DXGI_FORMAT_R32_FLOAT;
    u.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
    HRESULT hr = dev11->CreateUnorderedAccessView(depth.d3d11.Get(), &u, &depth_uav);
    if (FAILED(hr)) return fail(why, failed("CreateUnorderedAccessView (depth)", hr));
    render_w = w;
    render_h = h;
    return true;
  }

  bool ensure_display_size(unsigned w, unsigned h, std::string& why) {
    if (w == 0 || h == 0) return fail(why, "display size is zero");
    if (w == display_w && h == display_h && output.d3d11) return true;
    destroy_context();
    display_w = display_h = 0;
    if (!make_shared(DXGI_FORMAT_R8G8B8A8_UNORM, w, h, true, output, why)) return false;
    display_w = w;
    display_h = h;
    return true;
  }

  bool record(const UpscaleParams& p, bool reset, std::string& why) {
    unsigned slot = next_allocator;
    if (!wait_for(allocator_done[slot])) return fail(why, "waiting for a command allocator failed");
    collect_timestamps();  // before this slot's timestamps are written again
    HRESULT hr = allocators[slot]->Reset();
    if (FAILED(hr)) return fail(why, failed("ID3D12CommandAllocator::Reset", hr));
    hr = list->Reset(allocators[slot].Get(), nullptr);
    if (FAILED(hr)) return fail(why, failed("ID3D12GraphicsCommandList::Reset", hr));
    if (timestamp_hz) list->EndQuery(timestamps.Get(), D3D12_QUERY_TYPE_TIMESTAMP, slot * 2);

    ID3D12Resource* inputs[] = {color.d3d12.Get(), depth.d3d12.Get(), motion.d3d12.Get()};
    D3D12_RESOURCE_BARRIER barriers[4] = {};
    for (unsigned i = 0; i < 4; ++i) {
      barriers[i].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
      barriers[i].Transition.pResource = i < 3 ? inputs[i] : output.d3d12.Get();
      barriers[i].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
      barriers[i].Transition.StateBefore = D3D12_RESOURCE_STATE_COMMON;
      barriers[i].Transition.StateAfter =
          i < 3 ? D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE : D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    }
    list->ResourceBarrier(4, barriers);

    ffxDispatchDescUpscale d{};
    d.header.type = FFX_API_DISPATCH_DESC_TYPE_UPSCALE;
    d.commandList = list.Get();
    d.color = ffxApiGetResourceDX12(color.d3d12.Get(), FFX_API_RESOURCE_STATE_COMPUTE_READ);
    d.depth = ffxApiGetResourceDX12(depth.d3d12.Get(), FFX_API_RESOURCE_STATE_COMPUTE_READ);
    d.motionVectors = ffxApiGetResourceDX12(motion.d3d12.Get(), FFX_API_RESOURCE_STATE_COMPUTE_READ);
    d.output = ffxApiGetResourceDX12(output.d3d12.Get(), FFX_API_RESOURCE_STATE_UNORDERED_ACCESS);
    d.jitterOffset = {p.jitter_x, p.jitter_y};
    // The game's vectors are UV, current minus previous; FSR wants pixels from current to previous.
    d.motionVectorScale = {-static_cast<float>(p.render_width), -static_cast<float>(p.render_height)};
    d.renderSize = {p.render_width, p.render_height};
    d.upscaleSize = {p.display_width, p.display_height};
    d.enableSharpening = false;  // the game's RCAS still runs afterwards
    d.frameTimeDelta = p.frame_ms;
    d.preExposure = 1.0f;
    d.reset = reset;
    d.cameraNear = p.near_m;
    d.cameraFar = p.far_m;
    d.cameraFovAngleVertical = p.fov_y_rad;
    d.viewSpaceToMetersFactor = 1.0f;
    d.flags = FFX_UPSCALE_FLAG_NON_LINEAR_COLOR_SRGB;
    ffxReturnCode_t rc = ffx.Dispatch(&context, &d.header);
    if (rc != FFX_API_RETURN_OK) {
      list->Close();
      return fail(why, failed("ffxDispatch", static_cast<long>(rc)));
    }

    for (auto& b : barriers) std::swap(b.Transition.StateBefore, b.Transition.StateAfter);
    list->ResourceBarrier(4, barriers);
    if (timestamp_hz) {
      list->EndQuery(timestamps.Get(), D3D12_QUERY_TYPE_TIMESTAMP, slot * 2 + 1);
      list->ResolveQueryData(timestamps.Get(), D3D12_QUERY_TYPE_TIMESTAMP, slot * 2, 2, timestamp_readback.Get(),
                             slot * 2 * sizeof(UINT64));
    }
    hr = list->Close();
    if (FAILED(hr)) return fail(why, failed("ID3D12GraphicsCommandList::Close", hr));
    return true;
  }
};

Upscaler::Upscaler(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
Upscaler::~Upscaler() = default;

std::unique_ptr<Upscaler> Upscaler::create(ID3D11Device* game, const Config& cfg, std::string& why) {
  auto m = std::make_unique<Impl>();

  if (FAILED(game->QueryInterface(IID_PPV_ARGS(&m->dev11)))) {
    why = "the game's device has no ID3D11Device1";
    return nullptr;
  }
  ComPtr<ID3D11Device5> dev5;
  if (FAILED(game->QueryInterface(IID_PPV_ARGS(&dev5)))) {
    why = "the game's device has no ID3D11Device5 (shared fences need Windows 10 1703 or later)";
    return nullptr;
  }
  ComPtr<ID3D11DeviceContext> imm;
  game->GetImmediateContext(&imm);
  if (!imm || FAILED(imm.As(&m->ctx4))) {
    why = "the game's immediate context has no ID3D11DeviceContext4";
    return nullptr;
  }

  ComPtr<IDXGIDevice> dxgi_dev;
  ComPtr<IDXGIAdapter> game_adapter;
  DXGI_ADAPTER_DESC ad{};
  HRESULT hr = game->QueryInterface(IID_PPV_ARGS(&dxgi_dev));
  if (SUCCEEDED(hr)) hr = dxgi_dev->GetAdapter(&game_adapter);
  if (SUCCEEDED(hr)) hr = game_adapter->GetDesc(&ad);
  if (FAILED(hr)) {
    why = failed("finding the game's graphics card", hr);
    return nullptr;
  }
  ComPtr<IDXGIFactory4> factory;
  hr = CreateDXGIFactory1(IID_PPV_ARGS(&factory));
  if (FAILED(hr)) {
    why = failed("CreateDXGIFactory1 (IDXGIFactory4)", hr);
    return nullptr;
  }
  ComPtr<IDXGIAdapter1> adapter;
  hr = factory->EnumAdapterByLuid(ad.AdapterLuid, IID_PPV_ARGS(&adapter));
  if (FAILED(hr)) {
    why = failed("EnumAdapterByLuid", hr);
    return nullptr;
  }
  hr = D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&m->dev12));
  if (FAILED(hr)) {
    why = failed("D3D12CreateDevice (no DirectX 12 on this graphics card?)", hr);
    return nullptr;
  }

  D3D12_COMMAND_QUEUE_DESC qd{};
  qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
  hr = m->dev12->CreateCommandQueue(&qd, IID_PPV_ARGS(&m->queue));
  if (FAILED(hr)) {
    why = failed("CreateCommandQueue", hr);
    return nullptr;
  }
  for (auto& a : m->allocators) {
    hr = m->dev12->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&a));
    if (FAILED(hr)) {
      why = failed("CreateCommandAllocator", hr);
      return nullptr;
    }
  }
  hr = m->dev12->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, m->allocators[0].Get(), nullptr,
                                   IID_PPV_ARGS(&m->list));
  if (SUCCEEDED(hr)) hr = m->list->Close();
  if (FAILED(hr)) {
    why = failed("CreateCommandList", hr);
    return nullptr;
  }
  m->make_timestamps();
  m->make_spans();

  hr = m->dev12->CreateFence(0, D3D12_FENCE_FLAG_SHARED, IID_PPV_ARGS(&m->fence12));
  if (FAILED(hr)) {
    why = failed("CreateFence (shared)", hr);
    return nullptr;
  }
  HANDLE fence_handle = nullptr;
  hr = m->dev12->CreateSharedHandle(m->fence12.Get(), nullptr, GENERIC_ALL, nullptr, &fence_handle);
  if (FAILED(hr)) {
    why = failed("CreateSharedHandle (fence)", hr);
    return nullptr;
  }
  hr = dev5->OpenSharedFence(fence_handle, IID_PPV_ARGS(&m->fence11));
  CloseHandle(fence_handle);
  if (FAILED(hr)) {
    why = failed("OpenSharedFence", hr);
    return nullptr;
  }
  m->fence_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  if (!m->fence_event) {
    why = failed("CreateEventW", static_cast<long>(GetLastError()));
    return nullptr;
  }

  const std::wstring folder = module_folder();
  if (folder.empty()) log::write("cannot find the mod's folder; looking for %ls on the default search path", kLoaderDll);
  std::wstring loader_path = folder + kLoaderDll;
  m->loader = LoadLibraryW(loader_path.c_str());
  if (!m->loader) {
    char buf[512];
    std::snprintf(buf, sizeof buf, "cannot load %ls (error %lu)", loader_path.c_str(), GetLastError());
    why = buf;
    return nullptr;
  }
  ffxLoadFunctions(&m->ffx, m->loader);
  if (!m->ffx.CreateContext || !m->ffx.DestroyContext || !m->ffx.Configure || !m->ffx.Query || !m->ffx.Dispatch) {
    why = "amd_fidelityfx_loader_dx12.dll lacks the ffx API functions";
    return nullptr;
  }

  if (cfg.upscaler == UpscalerChoice::Fsr3) {
    ffxQueryDescGetVersions q{};
    q.header.type = FFX_API_QUERY_DESC_TYPE_GET_VERSIONS;
    q.createDescType = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE;
    q.device = m->dev12.Get();
    uint64_t count = 0;
    q.outputCount = &count;
    ffxReturnCode_t rc = m->ffx.Query(nullptr, &q.header);
    std::vector<uint64_t> ids(count);
    std::vector<const char*> names(count);
    if (rc == FFX_API_RETURN_OK && count > 0) {
      q.versionIds = ids.data();
      q.versionNames = names.data();
      rc = m->ffx.Query(nullptr, &q.header);
    }
    if (rc != FFX_API_RETURN_OK) {
      why = failed("ffxQuery (upscaler versions)", static_cast<long>(rc));
      return nullptr;
    }
    for (uint64_t i = 0; i < count && i < ids.size(); ++i) {
      if (names[i] && std::string_view(names[i]).starts_with("3.1")) {
        m->override_version = true;
        m->version_id = ids[i];
        break;
      }
    }
    if (!m->override_version) {
      why = "AMD's loader offers no FSR 3.1 upscaler";
      return nullptr;
    }
  }

  // The FSR context itself is made at the first upscale, once the sizes are known: making one is the slow part of
  // starting, so a trial context here would double the pause.
  m->adapter_name = ad.Description;
  return std::unique_ptr<Upscaler>(new Upscaler(std::move(m)));
}

bool Upscaler::capture_scene(ID3D11DeviceContext* ctx, ID3D11ShaderResourceView* depth,
                             ID3D11ShaderResourceView* velocity, unsigned render_width, unsigned render_height,
                             std::string& why) {
  Impl& m = *impl_;
  if (!ctx || !depth || !velocity) return m.fail(why, "capture_scene got a null context or view");
  if (!m.ensure_render_size(render_width, render_height, why)) return false;
  if (!m.depth_cs) {
    HRESULT hr = m.dev11->CreateComputeShader(g_depth_copy_cs, sizeof g_depth_copy_cs, nullptr, &m.depth_cs);
    if (FAILED(hr)) return m.fail(why, failed("CreateComputeShader (depth copy)", hr));
  }
  if (!texture_of(depth, render_width, render_height, DXGI_FORMAT_UNKNOWN, DXGI_FORMAT_V408))
    return m.fail(why, "the depth view is not a 2D texture of render size");
  ComPtr<ID3D11Texture2D> vel =
      texture_of(velocity, render_width, render_height, DXGI_FORMAT_R16G16_TYPELESS, DXGI_FORMAT_R16G16_SINT);
  if (!vel) return m.fail(why, "the velocity view is not an R16G16 texture of render size");

  ID3D11ComputeShader* old_cs = nullptr;
  ID3D11ClassInstance* old_instances[D3D11_SHADER_MAX_INTERFACES] = {};
  UINT old_instance_count = D3D11_SHADER_MAX_INTERFACES;
  ID3D11ShaderResourceView* old_srv = nullptr;
  ID3D11UnorderedAccessView* old_uav = nullptr;
  ctx->CSGetShader(&old_cs, old_instances, &old_instance_count);
  ctx->CSGetShaderResources(0, 1, &old_srv);
  ctx->CSGetUnorderedAccessViews(0, 1, &old_uav);

  ID3D11UnorderedAccessView* uav = m.depth_uav.Get();
  ctx->CSSetShader(m.depth_cs.Get(), nullptr, 0);
  ctx->CSSetShaderResources(0, 1, &depth);
  ctx->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
  ctx->Dispatch((render_width + 7) / 8, (render_height + 7) / 8, 1);

  const UINT keep_counter = static_cast<UINT>(-1);
  ctx->CSSetShader(old_cs, old_instances, old_instance_count);
  ctx->CSSetShaderResources(0, 1, &old_srv);
  ctx->CSSetUnorderedAccessViews(0, 1, &old_uav, &keep_counter);
  if (old_cs) old_cs->Release();
  for (UINT i = 0; i < old_instance_count; ++i)
    if (old_instances[i]) old_instances[i]->Release();
  if (old_srv) old_srv->Release();
  if (old_uav) old_uav->Release();

  D3D11_BOX box{0, 0, 0, render_width, render_height, 1};
  ctx->CopySubresourceRegion(m.motion.d3d11.Get(), 0, 0, 0, 0, vel.Get(), 0, &box);
  return true;
}

bool Upscaler::upscale(ID3D11DeviceContext* ctx, ID3D11ShaderResourceView* color, ID3D11RenderTargetView* output,
                       const UpscaleParams& p, std::string& why) {
  Impl& m = *impl_;
  if (!ctx || !color || !output) return m.fail(why, "upscale got a null context or view");
  if (m.lost) return m.fail(why, "the D3D12 queue stopped signalling its fence");
  if (!m.ensure_render_size(p.render_width, p.render_height, why) ||
      !m.ensure_display_size(p.display_width, p.display_height, why))
    return false;
  ComPtr<ID3D11Texture2D> src =
      texture_of(color, p.render_width, p.render_height, DXGI_FORMAT_R8G8B8A8_TYPELESS, DXGI_FORMAT_R8G8B8A8_SINT);
  if (!src) return m.fail(why, "the colour view is not an R8G8B8A8 texture of render size");
  ComPtr<ID3D11Texture2D> dst =
      texture_of(output, p.display_width, p.display_height, DXGI_FORMAT_R8G8B8A8_TYPELESS, DXGI_FORMAT_R8G8B8A8_SINT);
  if (!dst) return m.fail(why, "the output view is not an R8G8B8A8 texture of display size");

  bool fresh = false;
  if (!m.context) {
    std::string msg;
    if (!m.create_context(p.render_width, p.render_height, p.display_width, p.display_height, m.context, msg))
      return m.fail(why, msg);
    fresh = true;
  }
  if (!m.record(p, p.reset || fresh, why)) return false;

  Impl::Span* span = nullptr;
  if (m.span_timing) {
    m.collect_spans();
    Impl::Span& s = m.spans[m.next_span];
    if (!s.pending) {
      span = &s;
      m.next_span = (m.next_span + 1) % kSpans;
      ctx->Begin(s.disjoint.Get());
      ctx->End(s.begin.Get());
    }
  }

  D3D11_BOX in_box{0, 0, 0, p.render_width, p.render_height, 1};
  ctx->CopySubresourceRegion(m.color.d3d11.Get(), 0, 0, 0, 0, src.Get(), 0, &in_box);
  const bool handed = m.hand_over(ctx, why);
  if (handed) {
    D3D11_BOX out_box{0, 0, 0, p.display_width, p.display_height, 1};
    ctx->CopySubresourceRegion(dst.Get(), 0, 0, 0, 0, m.output.d3d11.Get(), 0, &out_box);
  }
  if (span) {
    ctx->End(span->end.Get());
    ctx->End(span->disjoint.Get());
    span->pending = true;
  }
  return handed;
}

const std::string& Upscaler::version_name() const { return impl_->name; }

Upscaler::GpuTime Upscaler::take_gpu_time() {
  Impl& m = *impl_;
  m.collect_timestamps();
  if (m.span_timing) m.collect_spans();
  const GpuTime t{m.gpu_ms, m.gpu_frames, m.span_ms, m.span_frames};
  m.gpu_ms = m.span_ms = 0.0;
  m.gpu_frames = m.span_frames = 0;
  return t;
}

}  // namespace cotw
