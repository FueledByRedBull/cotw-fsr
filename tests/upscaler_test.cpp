// Runs the upscaler on the machine's graphics card with game-like textures: reversed-Z D32S8 depth, R16G16_FLOAT
// velocity, a solid R8G8B8A8 colour and a 2x (and a 1.5x) typeless output. Checks that the output comes back as
// the input colour, that capture_scene leaves the compute state alone, and that the FSR 3 choice gives FSR 3.1.
// Exits 77 (skipped) only when there is no DirectX 12 graphics card.
#include <windows.h>

#include <d3d11.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "config.h"
#include "depth_copy_cs.h"
#include "upscaler.h"

using Microsoft::WRL::ComPtr;

namespace {

int fail(const std::string& what) {
  std::fprintf(stderr, "FAIL: %s\n", what.c_str());
  return 1;
}

struct Scene {
  unsigned rw, rh, dw, dh;
  unsigned char rgba[4];
  ComPtr<ID3D11ShaderResourceView> depth, velocity, color;
  ComPtr<ID3D11Texture2D> output, readback;
  ComPtr<ID3D11RenderTargetView> output_rtv;
};

bool make_scene(ID3D11Device* dev, ID3D11DeviceContext* ctx, Scene& s) {
  D3D11_TEXTURE2D_DESC d{s.rw, s.rh, 1, 1, DXGI_FORMAT_R32G8X24_TYPELESS, {1, 0}, D3D11_USAGE_DEFAULT,
                         D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE, 0, 0};
  ComPtr<ID3D11Texture2D> depth;
  if (FAILED(dev->CreateTexture2D(&d, nullptr, &depth))) return false;
  D3D11_DEPTH_STENCIL_VIEW_DESC dsv_desc{};
  dsv_desc.Format = DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
  dsv_desc.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
  ComPtr<ID3D11DepthStencilView> dsv;
  if (FAILED(dev->CreateDepthStencilView(depth.Get(), &dsv_desc, &dsv))) return false;
  ctx->ClearDepthStencilView(dsv.Get(), D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 0.25f, 0);
  D3D11_SHADER_RESOURCE_VIEW_DESC srv{};
  srv.Format = DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
  srv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
  srv.Texture2D.MipLevels = 1;
  if (FAILED(dev->CreateShaderResourceView(depth.Get(), &srv, &s.depth))) return false;

  std::vector<unsigned> zeros(s.rw * s.rh, 0);
  D3D11_SUBRESOURCE_DATA init{zeros.data(), s.rw * 4, 0};
  d.Format = DXGI_FORMAT_R16G16_FLOAT;
  d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
  ComPtr<ID3D11Texture2D> velocity;
  if (FAILED(dev->CreateTexture2D(&d, &init, &velocity))) return false;
  if (FAILED(dev->CreateShaderResourceView(velocity.Get(), nullptr, &s.velocity))) return false;

  std::vector<unsigned> pixels(s.rw * s.rh);
  unsigned packed = s.rgba[0] | s.rgba[1] << 8 | s.rgba[2] << 16 | static_cast<unsigned>(s.rgba[3]) << 24;
  for (auto& px : pixels) px = packed;
  init.pSysMem = pixels.data();
  d.Format = DXGI_FORMAT_R8G8B8A8_TYPELESS;
  ComPtr<ID3D11Texture2D> color;
  if (FAILED(dev->CreateTexture2D(&d, &init, &color))) return false;
  srv.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
  if (FAILED(dev->CreateShaderResourceView(color.Get(), &srv, &s.color))) return false;

  d.Width = s.dw;
  d.Height = s.dh;
  d.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
  if (FAILED(dev->CreateTexture2D(&d, nullptr, &s.output))) return false;
  D3D11_RENDER_TARGET_VIEW_DESC rtv{};
  rtv.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
  rtv.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
  if (FAILED(dev->CreateRenderTargetView(s.output.Get(), &rtv, &s.output_rtv))) return false;
  const float black[4] = {0, 0, 0, 0};
  ctx->ClearRenderTargetView(s.output_rtv.Get(), black);

  d.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
  d.Usage = D3D11_USAGE_STAGING;
  d.BindFlags = 0;
  d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  return SUCCEEDED(dev->CreateTexture2D(&d, nullptr, &s.readback));
}

// Binds sentinels to the compute slots capture_scene uses and checks they are still bound afterwards.
struct ComputeState {
  ComPtr<ID3D11ComputeShader> cs;
  ComPtr<ID3D11ShaderResourceView> srv;
  ComPtr<ID3D11UnorderedAccessView> uav;

  bool make(ID3D11Device* dev) {
    if (FAILED(dev->CreateComputeShader(g_depth_copy_cs, sizeof g_depth_copy_cs, nullptr, &cs))) return false;
    D3D11_TEXTURE2D_DESC d{4, 4, 1, 1, DXGI_FORMAT_R32_FLOAT, {1, 0}, D3D11_USAGE_DEFAULT,
                           D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS, 0, 0};
    ComPtr<ID3D11Texture2D> a, b;
    if (FAILED(dev->CreateTexture2D(&d, nullptr, &a)) || FAILED(dev->CreateTexture2D(&d, nullptr, &b))) return false;
    return SUCCEEDED(dev->CreateShaderResourceView(a.Get(), nullptr, &srv)) &&
           SUCCEEDED(dev->CreateUnorderedAccessView(b.Get(), nullptr, &uav));
  }
  void bind(ID3D11DeviceContext* ctx) {
    ctx->CSSetShader(cs.Get(), nullptr, 0);
    ID3D11ShaderResourceView* s = srv.Get();
    ID3D11UnorderedAccessView* u = uav.Get();
    ctx->CSSetShaderResources(0, 1, &s);
    ctx->CSSetUnorderedAccessViews(0, 1, &u, nullptr);
  }
  bool intact(ID3D11DeviceContext* ctx) {
    ComPtr<ID3D11ComputeShader> c;
    ComPtr<ID3D11ShaderResourceView> s;
    ComPtr<ID3D11UnorderedAccessView> u;
    ctx->CSGetShader(&c, nullptr, nullptr);
    ctx->CSGetShaderResources(0, 1, &s);
    ctx->CSGetUnorderedAccessViews(0, 1, &u);
    return c == cs && s == srv && u == uav;
  }
};

// Runs `frames` frames and checks every output pixel is within `tolerance` of the input colour.
std::string run(cotw::Upscaler& up, ID3D11DeviceContext* ctx, ComputeState& state, Scene& s, int frames,
                int tolerance) {
  std::string why;
  for (int i = 0; i < frames; ++i) {
    state.bind(ctx);
    if (!up.capture_scene(ctx, s.depth.Get(), s.velocity.Get(), s.rw, s.rh, why)) return "capture_scene: " + why;
    if (!state.intact(ctx)) return "capture_scene changed the compute shader state";
    cotw::UpscaleParams p{};
    p.render_width = s.rw;
    p.render_height = s.rh;
    p.display_width = s.dw;
    p.display_height = s.dh;
    p.jitter_x = (i % 2 ? 0.25f : -0.25f);
    p.jitter_y = (i / 2 % 2 ? 0.25f : -0.25f);
    p.near_m = 0.01f;
    p.far_m = 40000.0f;
    p.fov_y_rad = 1.0f;
    p.frame_ms = 16.7f;
    p.reset = i == 0;
    if (!up.upscale(ctx, s.color.Get(), s.output_rtv.Get(), p, why)) return "upscale: " + why;
  }
  ctx->CopyResource(s.readback.Get(), s.output.Get());
  D3D11_MAPPED_SUBRESOURCE map{};
  if (FAILED(ctx->Map(s.readback.Get(), 0, D3D11_MAP_READ, 0, &map))) return "cannot read the output back";
  int worst = 0;
  double sum[3] = {};
  for (unsigned y = 0; y < s.dh; ++y) {
    auto row = static_cast<const unsigned char*>(map.pData) + y * map.RowPitch;
    for (unsigned x = 0; x < s.dw; ++x)
      for (int c = 0; c < 3; ++c) {
        int v = row[x * 4 + c];
        sum[c] += v;
        worst = std::max(worst, std::abs(v - s.rgba[c]));
      }
  }
  ctx->Unmap(s.readback.Get(), 0);
  double n = static_cast<double>(s.dw) * s.dh;
  std::printf("  %ux%u -> %ux%u, %d frames: in (%u, %u, %u), out mean (%.1f, %.1f, %.1f), worst pixel off by %d\n",
              s.rw, s.rh, s.dw, s.dh, frames, s.rgba[0], s.rgba[1], s.rgba[2], sum[0] / n, sum[1] / n, sum[2] / n,
              worst);
  if (worst > tolerance) return "the output does not match the input colour";
  return {};
}

std::string read_log() {
  wchar_t buf[MAX_PATH];
  DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
  std::wstring path(buf, n);
  path = path.substr(0, path.find_last_of(L"\\/") + 1) + L"cotw-fsr.log";
  std::ifstream in(path);
  std::stringstream text;
  text << in.rdbuf();
  return text.str();
}

}  // namespace

int main() {
  ComPtr<IDXGIFactory1> factory;
  if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return fail("CreateDXGIFactory1");
  ComPtr<IDXGIAdapter1> adapter;
  DXGI_ADAPTER_DESC1 ad{};
  for (UINT i = 0;; ++i) {
    ComPtr<IDXGIAdapter1> a;
    if (factory->EnumAdapters1(i, &a) == DXGI_ERROR_NOT_FOUND) break;
    DXGI_ADAPTER_DESC1 desc;
    a->GetDesc1(&desc);
    if (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) continue;
    if (SUCCEEDED(D3D12CreateDevice(a.Get(), D3D_FEATURE_LEVEL_11_0, __uuidof(ID3D12Device), nullptr))) {
      adapter = a;
      ad = desc;
      break;
    }
  }
  if (!adapter) {
    std::printf("skipped: no DirectX 12 graphics card\n");
    return 77;
  }
  std::printf("graphics card: %ls\n", ad.Description);

  // The system's d3d11.dll by full search path: the build puts the mod's own d3d11.dll next to this test.
  HMODULE d3d11 = LoadLibraryExW(L"d3d11.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
  auto create_device =
      d3d11 ? reinterpret_cast<PFN_D3D11_CREATE_DEVICE>(GetProcAddress(d3d11, "D3D11CreateDevice")) : nullptr;
  if (!create_device) return fail("cannot load the system's d3d11.dll");
  ComPtr<ID3D11Device> dev;
  ComPtr<ID3D11DeviceContext> ctx;
  const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
  if (FAILED(create_device(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, levels, 2, D3D11_SDK_VERSION, &dev,
                           nullptr, &ctx)))
    return fail("D3D11CreateDevice on that card");

  ComputeState state;
  if (!state.make(dev.Get())) return fail("cannot make the compute sentinels");
  Scene twice{320, 180, 640, 360, {200, 120, 40, 255}};
  Scene quality{400, 240, 600, 360, {30, 90, 220, 255}};
  if (!make_scene(dev.Get(), ctx.Get(), twice) || !make_scene(dev.Get(), ctx.Get(), quality))
    return fail("cannot make the game-like textures");
  const int tolerance = 4;

  std::string why;
  {
    cotw::Config cfg;
    auto up = cotw::Upscaler::create(dev.Get(), cfg, why);
    if (!up) return fail("create (auto): " + why);
    std::string err = run(*up, ctx.Get(), state, twice, 10, tolerance);
    if (!err.empty()) return fail("auto: " + err);
    std::printf("auto: %s\n", up->version_name().c_str());
    if (up->version_name().rfind("FSR ", 0) != 0) return fail("the version name does not start with \"FSR \"");
    if (read_log().find(up->version_name()) == std::string::npos) return fail("the chosen version was not logged");
    // Timing never waits for the GPU, so poll for up to a second until both kinds of timestamp are in.
    ctx->Flush();
    cotw::Upscaler::GpuTime gpu{};
    for (int i = 0; i < 100 && (gpu.frames == 0 || gpu.span_frames == 0); ++i) {
      const cotw::Upscaler::GpuTime t = up->take_gpu_time();
      gpu.ms += t.ms;
      gpu.frames += t.frames;
      gpu.span_ms += t.span_ms;
      gpu.span_frames += t.span_frames;
      Sleep(10);
    }
    std::printf("FSR on the GPU: %.3f ms over %u frames; with the hand-over %.3f ms over %u frames\n",
                gpu.frames ? gpu.ms / gpu.frames : 0.0, gpu.frames,
                gpu.span_frames ? gpu.span_ms / gpu.span_frames : 0.0, gpu.span_frames);
    if (gpu.frames == 0 || !(gpu.ms > 0.0)) return fail("no FSR GPU time came back after 10 upscales");
    if (gpu.span_frames == 0 || !(gpu.span_ms > 0.0)) return fail("no hand-over time came back after 10 upscales");
    const cotw::Upscaler::GpuTime again = up->take_gpu_time();
    if (again.frames != 0 || again.span_frames != 0) return fail("the GPU times were not cleared once taken");
    err = run(*up, ctx.Get(), state, quality, 5, tolerance);
    if (!err.empty()) return fail("auto, after a size change: " + err);
  }
  {
    cotw::Config cfg;
    cfg.upscaler = cotw::UpscalerChoice::Fsr3;
    auto up = cotw::Upscaler::create(dev.Get(), cfg, why);
    if (!up) return fail("create (fsr3): " + why);
    std::string err = run(*up, ctx.Get(), state, twice, 10, tolerance);
    if (!err.empty()) return fail("fsr3: " + err);
    std::printf("fsr3: %s\n", up->version_name().c_str());
    if (up->version_name().rfind("FSR 3.1", 0) != 0) return fail("the fsr3 choice did not give FSR 3.1");
  }
  std::printf("ok\n");
  return 0;
}
