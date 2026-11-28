// Drives the hooks on a real graphics card with stand-in TAA and EASU shaders and game-like textures, frame by frame:
// the first frame runs both shaders, then the TAA draw becomes a copy and FSR replaces EASU; a frame without EASU
// (the game's FSR set to Off) brings the real TAA back until EASU returns. Also checks the sharper sampler twin, which
// PSSetSamplers binds only while the mod upscales, and that a second device does not take the hooks over.
// Exits 77 (skipped) when there is no hardware D3D11 device or the upscaler cannot run on this machine.
#include <windows.h>

#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "hooks.h"
#include "hooks_testing.h"

#pragma comment(lib, "d3dcompiler.lib")

using Microsoft::WRL::ComPtr;

namespace {

constexpr UINT kRenderW = 320, kRenderH = 180, kDisplayW = 640, kDisplayH = 360;

// A: the TAA shader's colour. B: the EASU shader's colour. C: the scene at TAA t0. D: the colour at EASU t0.
constexpr float kA[3] = {1.0f, 0.0f, 0.0f};
constexpr unsigned char kB[4] = {0, 255, 0, 255};
constexpr float kC[4] = {0.25f, 0.5f, 0.75f, 1.0f};
constexpr unsigned char kD[4] = {200, 120, 40, 255};
constexpr int kFsrTolerance = 4;  // as upscaler_test, for FSR's output of a solid colour

int fail(const std::string& what) {
  std::fprintf(stderr, "FAIL: %s\n", what.c_str());
  return 1;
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

// A failed check is a skip, not a failure, when the mod logged that FSR cannot run here.
int fail_or_skip(const std::string& what) {
  const std::string log = read_log();
  const auto at = log.find("the upscaler cannot run");
  if (at != std::string::npos) {
    std::printf("skipped: %s\n", log.substr(at, log.find('\n', at) - at).c_str());
    return 77;
  }
  return fail(what);
}

const char kShaders[] = R"(
float4 vs(uint id : SV_VertexID) : SV_Position {
  float2 uv = float2((id << 1) & 2, id & 2);
  return float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
}
float4 ps_taa() : SV_Target { return float4(1, 0, 0, 1); }
float4 ps_easu() : SV_Target { return float4(0, 1, 0, 1); }
)";

ComPtr<ID3DBlob> compile(const char* entry, const char* target) {
  ComPtr<ID3DBlob> code, errors;
  if (FAILED(D3DCompile(kShaders, sizeof kShaders - 1, "frame_test", nullptr, nullptr, entry, target, 0, 0, &code,
                        &errors))) {
    std::fprintf(stderr, "%s\n", errors ? static_cast<const char*>(errors->GetBufferPointer()) : entry);
    return nullptr;
  }
  return code;
}

struct Gpu {
  ComPtr<ID3D11Device> device;
  ComPtr<ID3D11DeviceContext> ctx;
  ComPtr<ID3D11VertexShader> vs;
  ComPtr<ID3D11PixelShader> ps_taa, ps_easu;
  // TAA: t0 scene, t2 velocity, t3 depth, RT0 the resolve target; cb1 the TAA constants, VS cb0 the Globals.
  ComPtr<ID3D11Texture2D> taa_target, taa_readback;
  ComPtr<ID3D11ShaderResourceView> scene, velocity, depth;
  ComPtr<ID3D11RenderTargetView> taa_rtv;
  ComPtr<ID3D11Buffer> cb1, globals;
  // EASU: t0 the tonemapped colour at render size, RT0 at display size.
  ComPtr<ID3D11ShaderResourceView> color;
  ComPtr<ID3D11Texture2D> display, display_readback;
  ComPtr<ID3D11RenderTargetView> display_rtv;
};

bool make_textures(Gpu& g) {
  ID3D11Device* dev = g.device.Get();
  // The game's scene and resolve target: R11G11B10_FLOAT. The scene is cleared to C.
  D3D11_TEXTURE2D_DESC d{kRenderW, kRenderH, 1, 1, DXGI_FORMAT_R11G11B10_FLOAT, {1, 0}, D3D11_USAGE_DEFAULT,
                         D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, 0, 0};
  ComPtr<ID3D11Texture2D> scene;
  ComPtr<ID3D11RenderTargetView> scene_rtv;
  if (FAILED(dev->CreateTexture2D(&d, nullptr, &scene)) ||
      FAILED(dev->CreateShaderResourceView(scene.Get(), nullptr, &g.scene)) ||
      FAILED(dev->CreateRenderTargetView(scene.Get(), nullptr, &scene_rtv)))
    return false;
  g.ctx->ClearRenderTargetView(scene_rtv.Get(), kC);
  if (FAILED(dev->CreateTexture2D(&d, nullptr, &g.taa_target)) ||
      FAILED(dev->CreateRenderTargetView(g.taa_target.Get(), nullptr, &g.taa_rtv)))
    return false;
  d.Usage = D3D11_USAGE_STAGING;
  d.BindFlags = 0;
  d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  if (FAILED(dev->CreateTexture2D(&d, nullptr, &g.taa_readback))) return false;

  // Reversed-Z D32S8 depth viewed as R32_FLOAT_X8X24_TYPELESS, as the game binds it.
  d = {kRenderW, kRenderH, 1, 1, DXGI_FORMAT_R32G8X24_TYPELESS, {1, 0}, D3D11_USAGE_DEFAULT,
       D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE, 0, 0};
  ComPtr<ID3D11Texture2D> depth;
  if (FAILED(dev->CreateTexture2D(&d, nullptr, &depth))) return false;
  D3D11_DEPTH_STENCIL_VIEW_DESC dsv_desc{};
  dsv_desc.Format = DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
  dsv_desc.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
  ComPtr<ID3D11DepthStencilView> dsv;
  if (FAILED(dev->CreateDepthStencilView(depth.Get(), &dsv_desc, &dsv))) return false;
  g.ctx->ClearDepthStencilView(dsv.Get(), D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 0.25f, 0);
  D3D11_SHADER_RESOURCE_VIEW_DESC srv{};
  srv.Format = DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
  srv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
  srv.Texture2D.MipLevels = 1;
  if (FAILED(dev->CreateShaderResourceView(depth.Get(), &srv, &g.depth))) return false;

  // Still camera: zero motion.
  std::vector<unsigned> pixels(kRenderW * kRenderH, 0);
  D3D11_SUBRESOURCE_DATA init{pixels.data(), kRenderW * 4, 0};
  d.Format = DXGI_FORMAT_R16G16_FLOAT;
  d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
  ComPtr<ID3D11Texture2D> velocity;
  if (FAILED(dev->CreateTexture2D(&d, &init, &velocity)) ||
      FAILED(dev->CreateShaderResourceView(velocity.Get(), nullptr, &g.velocity)))
    return false;

  // EASU's input: a typeless texture filled with D, viewed as R8G8B8A8_UNORM.
  const unsigned packed = kD[0] | kD[1] << 8 | kD[2] << 16 | static_cast<unsigned>(kD[3]) << 24;
  std::fill(pixels.begin(), pixels.end(), packed);
  d.Format = DXGI_FORMAT_R8G8B8A8_TYPELESS;
  ComPtr<ID3D11Texture2D> color;
  if (FAILED(dev->CreateTexture2D(&d, &init, &color))) return false;
  srv.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
  if (FAILED(dev->CreateShaderResourceView(color.Get(), &srv, &g.color))) return false;

  // EASU's output at display size.
  d.Width = kDisplayW;
  d.Height = kDisplayH;
  d.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
  if (FAILED(dev->CreateTexture2D(&d, nullptr, &g.display))) return false;
  D3D11_RENDER_TARGET_VIEW_DESC rtv{};
  rtv.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
  rtv.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
  if (FAILED(dev->CreateRenderTargetView(g.display.Get(), &rtv, &g.display_rtv))) return false;
  d.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
  d.Usage = D3D11_USAGE_STAGING;
  d.BindFlags = 0;
  d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  if (FAILED(dev->CreateTexture2D(&d, nullptr, &g.display_readback))) return false;

  D3D11_BUFFER_DESC bd{48, D3D11_USAGE_DYNAMIC, D3D11_BIND_CONSTANT_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0};
  if (FAILED(dev->CreateBuffer(&bd, nullptr, &g.cb1))) return false;
  bd.ByteWidth = 528;
  return SUCCEEDED(dev->CreateBuffer(&bd, nullptr, &g.globals));
}

bool write_buffer(ID3D11DeviceContext* ctx, ID3D11Buffer* buffer, UINT offset, const void* data, UINT bytes) {
  D3D11_MAPPED_SUBRESOURCE m{};
  if (FAILED(ctx->Map(buffer, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return false;
  std::memset(m.pData, 0, offset);
  std::memcpy(static_cast<unsigned char*>(m.pData) + offset, data, bytes);
  ctx->Unmap(buffer, 0);
  return true;
}

// The TAA pass of frame `n`: clears both targets, writes the Globals and (with the TAA shader bound) cb1, draws.
bool taa_pass(Gpu& g, int n) {
  ID3D11DeviceContext* c = g.ctx.Get();
  const float black[4] = {0, 0, 0, 0};
  c->ClearRenderTargetView(g.taa_rtv.Get(), black);
  c->ClearRenderTargetView(g.display_rtv.Get(), black);

  // ViewProj by columns: a 60 degree reversed-Z perspective at the render aspect.
  const float f = 1.0f / std::tan(1.04719755f / 2.0f), aspect = static_cast<float>(kRenderW) / kRenderH;
  const float near_m = 0.01f, far_m = 40000.0f;
  float view_proj[16] = {};
  view_proj[0] = f / aspect;
  view_proj[5] = f;
  view_proj[10] = near_m / (near_m - far_m);
  view_proj[11] = 1.0f;
  view_proj[14] = -far_m * near_m / (near_m - far_m);
  if (!write_buffer(c, g.globals.Get(), 464, view_proj, sizeof view_proj)) return false;

  ID3D11RenderTargetView* rtv = g.taa_rtv.Get();
  c->OMSetRenderTargets(1, &rtv, nullptr);
  D3D11_VIEWPORT vp{0, 0, kRenderW, kRenderH, 0, 1};
  c->RSSetViewports(1, &vp);
  c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  c->VSSetShader(g.vs.Get(), nullptr, 0);
  c->VSSetConstantBuffers(0, 1, g.globals.GetAddressOf());
  ID3D11ShaderResourceView* srvs[4] = {g.scene.Get(), nullptr, g.velocity.Get(), g.depth.Get()};
  c->PSSetShaderResources(0, 4, srvs);
  c->PSSetConstantBuffers(1, 1, g.cb1.GetAddressOf());
  c->PSSetShader(g.ps_taa.Get(), nullptr, 0);

  const float jx = (n % 2 ? 0.25f : -0.25f), jy = (n / 2 % 2 ? 0.25f : -0.25f);
  const float w = kRenderW, h = kRenderH;
  const float cb1[12] = {jx * 2, jy * 2, 100.0f, 2.5e-5f, n == 1 ? 1.0f : 0.0f, w, h, 0.5f,
                         1 / w,  1 / h,  1 - 1 / w, 1 - 1 / h};
  if (!write_buffer(c, g.cb1.Get(), 0, cb1, sizeof cb1)) return false;
  c->Draw(3, 0);
  return true;
}

// The EASU pass with `color` at t0: g.color as the game binds it, or another view to make the upscaler fail.
void easu_pass(Gpu& g, ID3D11ShaderResourceView* color) {
  ID3D11DeviceContext* c = g.ctx.Get();
  ID3D11ShaderResourceView* none[4] = {};
  c->PSSetShaderResources(0, 4, none);
  ID3D11RenderTargetView* rtv = g.display_rtv.Get();
  c->OMSetRenderTargets(1, &rtv, nullptr);
  D3D11_VIEWPORT vp{0, 0, kDisplayW, kDisplayH, 0, 1};
  c->RSSetViewports(1, &vp);
  c->PSSetShaderResources(0, 1, &color);
  c->PSSetShader(g.ps_easu.Get(), nullptr, 0);
  c->Draw(3, 0);
}

float small_float(unsigned bits, int mantissa_bits) {
  const unsigned m = bits & ((1u << mantissa_bits) - 1), e = bits >> mantissa_bits;
  if (e == 0) return std::ldexp(static_cast<float>(m), -14 - mantissa_bits);
  return std::ldexp(1.0f + static_cast<float>(m) / static_cast<float>(1u << mantissa_bits), static_cast<int>(e) - 15);
}

// Every pixel of the TAA target is `rgb` (R11G11B10_FLOAT, decoded). Prints the first pixel when it is not.
bool taa_target_is(Gpu& g, const float rgb[3], const char* name) {
  g.ctx->CopyResource(g.taa_readback.Get(), g.taa_target.Get());
  D3D11_MAPPED_SUBRESOURCE m{};
  if (FAILED(g.ctx->Map(g.taa_readback.Get(), 0, D3D11_MAP_READ, 0, &m))) return false;
  bool ok = true;
  float first[3] = {};
  for (UINT y = 0; y < kRenderH && ok; ++y) {
    const auto* row = reinterpret_cast<const unsigned*>(static_cast<const unsigned char*>(m.pData) + y * m.RowPitch);
    for (UINT x = 0; x < kRenderW && ok; ++x) {
      const unsigned p = row[x];
      const float v[3] = {small_float(p & 0x7ff, 6), small_float(p >> 11 & 0x7ff, 6), small_float(p >> 22, 5)};
      if (x == 0 && y == 0) std::copy(v, v + 3, first);
      for (int i = 0; i < 3; ++i) ok = ok && std::fabs(v[i] - rgb[i]) < 0.01f;
    }
  }
  g.ctx->Unmap(g.taa_readback.Get(), 0);
  if (!ok)
    std::fprintf(stderr, "  TAA target: want %s (%.3f, %.3f, %.3f), first pixel (%.3f, %.3f, %.3f)\n", name, rgb[0],
                 rgb[1], rgb[2], first[0], first[1], first[2]);
  return ok;
}

// The FSR label's corner of the display target: top right, well inside this rectangle at 640x360.
bool in_label_corner(UINT x, UINT y) { return x >= kDisplayW / 2 && y < kDisplayH / 4; }

// Every pixel of the display target is within `tolerance` of `rgba` (8-bit, RGB only), except the label corner on a
// frame where the label is due.
bool display_is(Gpu& g, const unsigned char rgba[4], int tolerance, const char* name, bool label_due) {
  g.ctx->CopyResource(g.display_readback.Get(), g.display.Get());
  D3D11_MAPPED_SUBRESOURCE m{};
  if (FAILED(g.ctx->Map(g.display_readback.Get(), 0, D3D11_MAP_READ, 0, &m))) return false;
  int worst = 0;
  for (UINT y = 0; y < kDisplayH; ++y) {
    const auto* row = static_cast<const unsigned char*>(m.pData) + y * m.RowPitch;
    for (UINT x = 0; x < kDisplayW; ++x)
      if (!label_due || !in_label_corner(x, y))
        for (int i = 0; i < 3; ++i) worst = std::max(worst, std::abs(row[x * 4 + i] - rgba[i]));
  }
  const auto* p = static_cast<const unsigned char*>(m.pData);
  if (worst > tolerance)
    std::fprintf(stderr, "  display: want %s (%u, %u, %u), first pixel (%u, %u, %u), worst off by %d\n", name, rgba[0],
                 rgba[1], rgba[2], p[0], p[1], p[2], worst);
  g.ctx->Unmap(g.display_readback.Get(), 0);
  return worst <= tolerance;
}

// The label corner holds the label: dark box pixels (24, 24, 24) and near-white text pixels, neither of which the
// test's colours B and D come close to.
bool label_shown(Gpu& g) {
  g.ctx->CopyResource(g.display_readback.Get(), g.display.Get());
  D3D11_MAPPED_SUBRESOURCE m{};
  if (FAILED(g.ctx->Map(g.display_readback.Get(), 0, D3D11_MAP_READ, 0, &m))) return false;
  int box = 0, text = 0;
  for (UINT y = 0; y < kDisplayH; ++y) {
    const auto* row = static_cast<const unsigned char*>(m.pData) + y * m.RowPitch;
    for (UINT x = 0; x < kDisplayW; ++x) {
      if (!in_label_corner(x, y)) continue;
      const unsigned char* p = row + x * 4;
      if (p[0] == 24 && p[1] == 24 && p[2] == 24) ++box;
      if (p[0] > 200 && p[1] > 200 && p[2] > 200) ++text;
    }
  }
  g.ctx->Unmap(g.display_readback.Get(), 0);
  return box > 200 && text > 20;
}

D3D11_SAMPLER_DESC sampler_desc(float bias) {
  D3D11_SAMPLER_DESC desc{};
  desc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
  desc.AddressU = desc.AddressV = desc.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
  desc.MipLODBias = bias;
  desc.MaxAnisotropy = 1;
  desc.ComparisonFunc = D3D11_COMPARISON_NEVER;
  desc.MaxLOD = D3D11_FLOAT32_MAX;
  return desc;
}

float bias_of(ID3D11SamplerState* s) {
  D3D11_SAMPLER_DESC desc{};
  s->GetDesc(&desc);
  return desc.MipLODBias;
}

ComPtr<ID3D11SamplerState> twin_of(ID3D11SamplerState* s) {
  IUnknown* raw = nullptr;
  UINT size = sizeof raw;
  ComPtr<ID3D11SamplerState> twin;
  if (FAILED(s->GetPrivateData(cotw::hooks::testing::kSharperSampler, &size, &raw)) || !raw) return twin;
  raw->QueryInterface(IID_PPV_ARGS(&twin));
  raw->Release();  // GetPrivateData added a reference
  return twin;
}

// Binds `s` to PS slot 0 and returns what the context reports bound there.
ComPtr<ID3D11SamplerState> bind_sampler(ID3D11DeviceContext* ctx, ID3D11SamplerState* s) {
  ctx->PSSetSamplers(0, 1, &s);
  ComPtr<ID3D11SamplerState> bound;
  ctx->PSGetSamplers(0, 1, &bound);
  return bound;
}

ULONG refs(IUnknown* p) {
  p->AddRef();
  return p->Release();
}

// Binds `s` at slot 0 through the hook, so the twin cache sees it, then leaves the slot empty.
void bind_and_unbind(ID3D11DeviceContext* ctx, ID3D11SamplerState* s) {
  ctx->PSSetSamplers(0, 1, &s);
  ID3D11SamplerState* none = nullptr;
  ctx->PSSetSamplers(0, 1, &none);
}

bool close_to(float a, float b) { return std::fabs(a - b) < 1e-4f; }

// Nanoseconds a PSSetSamplers(0, 4, ...) call takes through the hook, over `calls` calls.
double time_set_samplers(ID3D11DeviceContext* ctx, ID3D11SamplerState* const (&samplers)[4], int calls) {
  LARGE_INTEGER t0{}, t1{}, freq{};
  QueryPerformanceFrequency(&freq);
  QueryPerformanceCounter(&t0);
  for (int i = 0; i < calls; ++i) ctx->PSSetSamplers(0, 4, samplers);
  QueryPerformanceCounter(&t1);
  return static_cast<double>(t1.QuadPart - t0.QuadPart) * 1e9 / static_cast<double>(freq.QuadPart) / calls;
}

// PS sampler slots 0 to 3 hold `want`.
bool samplers_bound(ID3D11DeviceContext* ctx, ID3D11SamplerState* const (&want)[4]) {
  ID3D11SamplerState* got[4] = {};
  ctx->PSGetSamplers(0, 4, got);
  bool ok = true;
  for (int i = 0; i < 4; ++i) {
    ok = ok && got[i] == want[i];
    if (got[i]) got[i]->Release();
  }
  return ok;
}

using PSSetShaderFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11PixelShader*, ID3D11ClassInstance* const*,
                                               UINT);
using PSSetSamplersFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, UINT, ID3D11SamplerState* const*);
using DrawFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, UINT);
using MapFn = HRESULT(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11Resource*, UINT, D3D11_MAP, UINT,
                                          D3D11_MAPPED_SUBRESOURCE*);
using UnmapFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11Resource*, UINT);

// Slots in the ID3D11DeviceContext function table, as d3d11.h lays it out.
constexpr int kPSSetShaderSlot = 9, kPSSetSamplersSlot = 10, kDrawSlot = 13, kMapSlot = 14, kUnmapSlot = 15;

// The runtime's own functions for a context, read from its function table before the hooks replace them, so the same
// call can be made with and without a hook in the way.
struct RuntimeCalls {
  PSSetShaderFn ps_set_shader;
  PSSetSamplersFn ps_set_samplers;
  DrawFn draw;
  MapFn map;
  UnmapFn unmap;
};

RuntimeCalls runtime_calls(ID3D11DeviceContext* ctx) {
  void* const* table = *reinterpret_cast<void* const* const*>(ctx);
  return {reinterpret_cast<PSSetShaderFn>(table[kPSSetShaderSlot]),
          reinterpret_cast<PSSetSamplersFn>(table[kPSSetSamplersSlot]), reinterpret_cast<DrawFn>(table[kDrawSlot]),
          reinterpret_cast<MapFn>(table[kMapSlot]), reinterpret_cast<UnmapFn>(table[kUnmapSlot])};
}

// Reads a table slot the way a call through the interface does, so a call made with the runtime's own pointer carries
// the same two loads and the difference to a hooked call is the hook.
void touch_slot(ID3D11DeviceContext* ctx, int slot) {
  (void)*static_cast<void* const volatile*>(&(*reinterpret_cast<void* const* const*>(ctx))[slot]);
}

// Nanoseconds a call takes, over the `calls` that run(calls) makes.
template <class Run>
double ns_a_call(Run& run, int calls) {
  LARGE_INTEGER t0{}, t1{}, freq{};
  QueryPerformanceFrequency(&freq);
  QueryPerformanceCounter(&t0);
  run(calls);
  QueryPerformanceCounter(&t1);
  return static_cast<double>(t1.QuadPart - t0.QuadPart) * 1e9 / static_cast<double>(freq.QuadPart) / calls;
}

constexpr int kOverheadRepeats = 31;

struct Overhead {
  double median, low, high;  // ns a call the hook adds: median and quartiles of the repeats
  double call;               // ns the runtime's call takes without the hook, median
  int calls;
};

// What the hook adds to one call: `hooked` and `plain` each make n calls of the same thing, through the context and
// through the runtime's own function. They run in turn on the same context, the order flipping each repeat.
template <class Hooked, class Plain>
Overhead hook_overhead(Hooked hooked, Plain plain, int calls) {
  hooked(calls);  // warm-up
  plain(calls);
  double added[kOverheadRepeats], base[kOverheadRepeats];
  for (int r = 0; r < kOverheadRepeats; ++r) {
    double with_hook = 0.0, without = 0.0;
    if (r % 2 == 0) {
      with_hook = ns_a_call(hooked, calls);
      without = ns_a_call(plain, calls);
    } else {
      without = ns_a_call(plain, calls);
      with_hook = ns_a_call(hooked, calls);
    }
    added[r] = with_hook - without;
    base[r] = without;
  }
  std::sort(added, added + kOverheadRepeats);
  std::sort(base, base + kOverheadRepeats);
  return {added[kOverheadRepeats / 2], added[kOverheadRepeats / 4], added[kOverheadRepeats * 3 / 4],
          base[kOverheadRepeats / 2], calls};
}

void print_overhead(const char* what, const Overhead& o) {
  std::printf("  %s: the hook adds %.1f ns a call (quartiles %.1f to %.1f; the runtime's call alone %.1f ns; median of "
              "%d repeats of %d calls)\n",
              what, o.median, o.low, o.high, o.call, kOverheadRepeats, o.calls);
}

// Written through Map and Unmap of `scratch` (a dynamic buffer), then read back through `staging`: all of `fill`.
bool map_round_trip(ID3D11DeviceContext* ctx, ID3D11Buffer* scratch, ID3D11Buffer* staging, unsigned char fill,
                    const RuntimeCalls* runtime) {
  D3D11_MAPPED_SUBRESOURCE m{};
  const HRESULT hr = runtime ? runtime->map(ctx, scratch, 0, D3D11_MAP_WRITE_DISCARD, 0, &m)
                             : ctx->Map(scratch, 0, D3D11_MAP_WRITE_DISCARD, 0, &m);
  if (FAILED(hr) || !m.pData) return false;
  std::memset(m.pData, fill, 64);
  if (runtime) runtime->unmap(ctx, scratch, 0);
  else ctx->Unmap(scratch, 0);
  ctx->CopyResource(staging, scratch);
  if (FAILED(ctx->Map(staging, 0, D3D11_MAP_READ, 0, &m))) return false;
  const auto* bytes = static_cast<const unsigned char*>(m.pData);
  bool same = true;
  for (int i = 0; i < 64; ++i) same = same && bytes[i] == fill;
  ctx->Unmap(staging, 0);
  return same;
}

// Prints what each hook adds to a call on the followed context, set against the runtime's own function for the same
// call, and checks the hooked calls still do what they did. Printed, not asserted: it depends on the machine. Before
// the first frame, so the runtime's Draw saved before the hooks went in is still the one in use.
std::string measure_hook_overhead(Gpu& g, const RuntimeCalls& rt, ID3D11PixelShader* plain_ps,
                                  ID3D11SamplerState* const (&samplers)[4]) {
  ID3D11DeviceContext* c = g.ctx.Get();
  ComPtr<ID3D11Buffer> scratch, staging;
  D3D11_BUFFER_DESC bd{64, D3D11_USAGE_DYNAMIC, D3D11_BIND_CONSTANT_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0};
  if (FAILED(g.device->CreateBuffer(&bd, nullptr, &scratch))) return "CreateBuffer (dynamic)";
  bd = {64, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0, 0};
  if (FAILED(g.device->CreateBuffer(&bd, nullptr, &staging))) return "CreateBuffer (staging)";

  // A pixel shader the hooks do not recognize, so these are the game's ordinary calls.
  ID3D11RenderTargetView* rtv = g.taa_rtv.Get();
  c->OMSetRenderTargets(1, &rtv, nullptr);
  const D3D11_VIEWPORT vp{0, 0, kRenderW, kRenderH, 0, 1};
  c->RSSetViewports(1, &vp);
  c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  c->VSSetShader(g.vs.Get(), nullptr, 0);
  c->PSSetShader(plain_ps, nullptr, 0);

  constexpr int kCalls = 200000, kMapCalls = 20000;
  std::printf("what the hooks add to a call, one context, the runtime's own function against the hooked call:\n");
  const Overhead draw = hook_overhead(
      [&](int n) {
        for (int i = 0; i < n; ++i) c->Draw(0, 0);
      },
      [&](int n) {
        for (int i = 0; i < n; ++i) {
          touch_slot(c, kDrawSlot);
          rt.draw(c, 0, 0);
        }
      },
      kCalls);
  print_overhead("Draw", draw);
  const Overhead shader = hook_overhead(
      [&](int n) {
        for (int i = 0; i < n; ++i) c->PSSetShader(plain_ps, nullptr, 0);
      },
      [&](int n) {
        for (int i = 0; i < n; ++i) {
          touch_slot(c, kPSSetShaderSlot);
          rt.ps_set_shader(c, plain_ps, nullptr, 0);
        }
      },
      kCalls);
  print_overhead("PSSetShader", shader);
  const Overhead set_samplers = hook_overhead(
      [&](int n) {
        for (int i = 0; i < n; ++i) c->PSSetSamplers(0, 4, samplers);
      },
      [&](int n) {
        for (int i = 0; i < n; ++i) {
          touch_slot(c, kPSSetSamplersSlot);
          rt.ps_set_samplers(c, 0, 4, samplers);
        }
      },
      kCalls);
  print_overhead("PSSetSamplers (passed through)", set_samplers);
  const Overhead maps = hook_overhead(
      [&](int n) {
        D3D11_MAPPED_SUBRESOURCE m{};
        for (int i = 0; i < n; ++i) {
          c->Map(scratch.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m);
          c->Unmap(scratch.Get(), 0);
        }
      },
      [&](int n) {
        D3D11_MAPPED_SUBRESOURCE m{};
        for (int i = 0; i < n; ++i) {
          touch_slot(c, kMapSlot);
          rt.map(c, scratch.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m);
          touch_slot(c, kUnmapSlot);
          rt.unmap(c, scratch.Get(), 0);
        }
      },
      kMapCalls);
  print_overhead("Map + Unmap", maps);
  std::printf("hook overhead per call: Draw %.1f ns, PSSetShader %.1f ns, PSSetSamplers %.1f ns, Map+Unmap %.1f ns\n",
              draw.median, shader.median, set_samplers.median, maps.median);

  // The hooked calls do what the runtime's do: the draw renders, the shader and samplers are bound, a mapped write
  // reaches the buffer.
  const float black[4] = {0, 0, 0, 0};
  c->ClearRenderTargetView(g.taa_rtv.Get(), black);
  c->Draw(3, 0);
  if (!taa_target_is(g, kA, "A")) return "a hooked Draw did not render";
  ComPtr<ID3D11PixelShader> bound;
  c->PSSetShader(nullptr, nullptr, 0);
  c->PSGetShader(&bound, nullptr, nullptr);
  if (bound) return "a hooked PSSetShader(null) left a shader bound";
  c->PSSetShader(plain_ps, nullptr, 0);
  c->PSGetShader(&bound, nullptr, nullptr);
  if (bound.Get() != plain_ps) return "a hooked PSSetShader did not bind the shader";
  c->PSSetSamplers(0, 4, samplers);
  if (!samplers_bound(c, samplers)) return "a hooked PSSetSamplers did not bind the samplers";
  if (!map_round_trip(c, scratch.Get(), staging.Get(), 0xA5, nullptr)) return "a hooked Map and Unmap lost the write";
  if (!map_round_trip(c, scratch.Get(), staging.Get(), 0x5A, &rt))
    return "the runtime's own Map and Unmap lost the write";
  return {};
}

std::size_t count_of(const std::string& text, const std::string& part) {
  std::size_t n = 0;
  for (std::size_t at = text.find(part); at != std::string::npos; at = text.find(part, at + part.size())) ++n;
  return n;
}

// The toggle key and the foreground window, as the test sets them.
bool g_key_down = false;
bool g_our_window_in_front = false;
bool fake_key_is_down(int) { return g_key_down; }
bool fake_our_window_in_front() { return g_our_window_in_front; }

}  // namespace

int main() {
  // The system's d3d11.dll by full search path: the build puts the mod's own d3d11.dll next to this test.
  HMODULE d3d11 = LoadLibraryExW(L"d3d11.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
  auto create_device =
      d3d11 ? reinterpret_cast<PFN_D3D11_CREATE_DEVICE>(GetProcAddress(d3d11, "D3D11CreateDevice")) : nullptr;
  if (!create_device) return fail("cannot load the system's d3d11.dll");
  const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
  Gpu g;
  if (FAILED(create_device(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, levels, 2, D3D11_SDK_VERSION, &g.device,
                           nullptr, &g.ctx))) {
    std::printf("skipped: no hardware D3D11 device\n");
    return 77;
  }
  // Made before the hooks, so it has no twin until it is asked for again through them.
  ComPtr<ID3D11SamplerState> early_sampler;
  const D3D11_SAMPLER_DESC early_desc = sampler_desc(-0.4f);
  if (FAILED(g.device->CreateSamplerState(&early_desc, &early_sampler))) return fail("CreateSamplerState (-0.4)");
  const RuntimeCalls runtime = runtime_calls(g.ctx.Get());
  cotw::hooks::install(g.device.Get(), g.ctx.Get());
  if (read_log().find("settings:") == std::string::npos) return fail("the hooks were not installed");

  ComPtr<ID3DBlob> vs = compile("vs", "vs_5_0"), taa = compile("ps_taa", "ps_5_0"),
                   easu = compile("ps_easu", "ps_5_0");
  if (!vs || !taa || !easu) return fail("the test shaders do not compile");
  if (FAILED(g.device->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, &g.vs)) ||
      FAILED(g.device->CreatePixelShader(taa->GetBufferPointer(), taa->GetBufferSize(), nullptr, &g.ps_taa)) ||
      FAILED(g.device->CreatePixelShader(easu->GetBufferPointer(), easu->GetBufferSize(), nullptr, &g.ps_easu)))
    return fail("shader creation through the hooked device");
  cotw::hooks::testing::register_shader(g.ps_taa.Get(), true);
  cotw::hooks::testing::register_shader(g.ps_easu.Get(), false);
  // The label and the frame-time line wait for the test, not the clock.
  cotw::hooks::testing::set_label_seconds(3600.0);
  cotw::hooks::testing::set_timing_seconds(3600.0);
  const std::string& label = cotw::hooks::testing::shown_label();
  if (!make_textures(g)) return fail("cannot make the game-like textures");

  // Samplers: the game's bias comes back unchanged; a negative one carries a twin with the extra -1.
  ComPtr<ID3D11SamplerState> scene_sampler, flat_sampler;
  D3D11_SAMPLER_DESC desc = sampler_desc(-0.58f);
  if (FAILED(g.device->CreateSamplerState(&desc, &scene_sampler))) return fail("CreateSamplerState (-0.58)");
  desc = sampler_desc(0.0f);
  if (FAILED(g.device->CreateSamplerState(&desc, &flat_sampler))) return fail("CreateSamplerState (0)");
  if (!close_to(bias_of(scene_sampler.Get()), -0.58f)) return fail("a sampler with bias -0.58 came back changed");
  const ComPtr<ID3D11SamplerState> twin = twin_of(scene_sampler.Get());
  if (!twin) return fail("a sampler with bias -0.58 has no sharper twin");
  if (!close_to(bias_of(twin.Get()), -1.58f)) {
    std::fprintf(stderr, "  twin bias %g\n", bias_of(twin.Get()));
    return fail("the sharper twin's bias is not -1.58");
  }
  if (bias_of(flat_sampler.Get()) != 0.0f || twin_of(flat_sampler.Get()))
    return fail("a sampler with bias 0 was changed or has a twin");
  if (twin_of(early_sampler.Get())) return fail("a sampler made before the hooks has a twin");

  // Four distinct samplers, three with a twin, for timing PSSetSamplers.
  ComPtr<ID3D11SamplerState> timed[3];
  const float timed_bias[3] = {-0.25f, -0.5f, -0.75f};
  for (int i = 0; i < 3; ++i) {
    desc = sampler_desc(timed_bias[i]);
    if (FAILED(g.device->CreateSamplerState(&desc, &timed[i]))) return fail("CreateSamplerState (timed)");
  }
  const ComPtr<ID3D11SamplerState> timed_twin[3] = {twin_of(timed[0].Get()), twin_of(timed[1].Get()),
                                                    twin_of(timed[2].Get())};
  if (!timed_twin[0] || !timed_twin[1] || !timed_twin[2]) return fail("a timed sampler has no twin");
  ID3D11SamplerState* const timed_set[4] = {timed[0].Get(), flat_sampler.Get(), timed[1].Get(), timed[2].Get()};
  ID3D11SamplerState* const timed_bound[4] = {timed_twin[0].Get(), flat_sampler.Get(), timed_twin[1].Get(),
                                              timed_twin[2].Get()};
  constexpr int kTimedCalls = 200000;

  ComPtr<ID3D11PixelShader> plain_ps;  // the TAA shader's code under a pixel shader the hooks do not recognize
  if (FAILED(g.device->CreatePixelShader(taa->GetBufferPointer(), taa->GetBufferSize(), nullptr, &plain_ps)))
    return fail("shader creation through the hooked device");
  const std::string overhead_error = measure_hook_overhead(g, runtime, plain_ps.Get(), timed_set);
  if (!overhead_error.empty()) return fail(overhead_error);

  const float c_rgb[3] = {kC[0], kC[1], kC[2]};
  auto frame = [&](int n, bool with_easu) {
    if (!taa_pass(g, n)) return false;
    if (with_easu) easu_pass(g, g.color.Get());
    return true;
  };

  // 1. The first frame runs both of the game's shaders.
  if (!frame(1, true)) return fail("frame 1: Map on the hooked context");
  if (!taa_target_is(g, kA, "A")) return fail_or_skip("frame 1: the TAA shader did not run");
  if (!display_is(g, kB, 1, "B", false)) return fail_or_skip("frame 1: the EASU shader did not run");
  if (label_shown(g) || !label.empty()) return fail("frame 1: the FSR label showed before the mod upscaled");

  // 2. After a frame with EASU, TAA becomes a copy of t0 and FSR replaces EASU.
  if (!frame(2, true)) return fail("frame 2: Map on the hooked context");
  if (!taa_target_is(g, c_rgb, "C")) return fail_or_skip("frame 2: the TAA draw was not replaced by a copy of t0");
  if (!display_is(g, kD, kFsrTolerance, "D", true)) return fail_or_skip("frame 2: FSR did not replace EASU");
  const std::string log2 = read_log();
  const size_t upscales = log2.find(" upscales ");
  if (upscales == std::string::npos) return fail("frame 2: no \"upscales\" line in the log");
  // The line is "<time> <version> upscales ..."; the time has no spaces.
  const size_t line_start = log2.rfind('\n', upscales) + 1;
  const size_t name_start = log2.find(' ', line_start) + 1;
  const std::string version = log2.substr(name_start, upscales - name_start);
  if (!label_shown(g)) return fail("frame 2: no FSR label after the first upscale");
  if (label != version) {
    std::fprintf(stderr, "  label \"%s\", upscaler \"%s\"\n", label.c_str(), version.c_str());
    return fail("frame 2: the label does not name the upscaler");
  }

  // 3. While the mod upscales, PSSetSamplers binds the twin.
  if (bind_sampler(g.ctx.Get(), scene_sampler.Get()) != twin)
    return fail("while upscaling, PSSetSamplers did not bind the sharper twin");
  const double upscaling_ns = time_set_samplers(g.ctx.Get(), timed_set, kTimedCalls);
  if (!samplers_bound(g.ctx.Get(), timed_bound))
    return fail("while upscaling, PSSetSamplers of four samplers did not bind the three twins and the flat one");

  //    A sampler bound before it had a twin, then asked for again (so it gets one), and a sampler made after the
  //    binds above are both bound as their twin.
  if (bind_sampler(g.ctx.Get(), early_sampler.Get()) != early_sampler)
    return fail("while upscaling, a sampler with no twin was not bound as it is");
  ComPtr<ID3D11SamplerState> early_again;
  if (FAILED(g.device->CreateSamplerState(&early_desc, &early_again))) return fail("CreateSamplerState (-0.4 again)");
  if (early_again != early_sampler) return fail("the same sampler description gave another sampler");
  const ComPtr<ID3D11SamplerState> early_twin = twin_of(early_sampler.Get());
  if (!early_twin) return fail("a sampler made before the hooks got no twin when asked for again");
  if (bind_sampler(g.ctx.Get(), early_sampler.Get()) != early_twin)
    return fail("while upscaling, a sampler that got its twin after it was bound was not bound as the twin");
  ComPtr<ID3D11SamplerState> late_sampler;
  desc = sampler_desc(-0.9f);
  if (FAILED(g.device->CreateSamplerState(&desc, &late_sampler))) return fail("CreateSamplerState (-0.9)");
  const ComPtr<ID3D11SamplerState> late_twin = twin_of(late_sampler.Get());
  if (!late_twin || bind_sampler(g.ctx.Get(), late_sampler.Get()) != late_twin)
    return fail("while upscaling, a sampler made after the others were bound was not bound as its twin");
  ID3D11DeviceContext* const ctx = g.ctx.Get();
  print_overhead("PSSetSamplers (while upscaling, binding the twins)",
                 hook_overhead(
                     [&](int n) {
                       for (int i = 0; i < n; ++i) ctx->PSSetSamplers(0, 4, timed_set);
                     },
                     [&](int n) {
                       for (int i = 0; i < n; ++i) {
                         touch_slot(ctx, kPSSetSamplersSlot);
                         runtime.ps_set_samplers(ctx, 0, 4, timed_set);
                       }
                     },
                     kTimedCalls));

  // 4. A frame without EASU (the game's FSR off): the next frame's TAA runs the real shader, and the game's own
  //    sampler is bound again.
  if (!frame(3, false)) return fail("frame 3: Map on the hooked context");
  if (!frame(4, false)) return fail("frame 4: Map on the hooked context");
  if (!taa_target_is(g, kA, "A")) return fail("frame 4: after a frame without EASU, the TAA shader did not run");
  if (bind_sampler(g.ctx.Get(), scene_sampler.Get()) != scene_sampler)
    return fail("while not upscaling, PSSetSamplers did not bind the game's sampler");
  const double passed_ns = time_set_samplers(g.ctx.Get(), timed_set, kTimedCalls);
  if (!samplers_bound(g.ctx.Get(), timed_set))
    return fail("while not upscaling, PSSetSamplers of four samplers did not bind the game's own");
  std::printf("PSSetSamplers: %.1f ns a call while upscaling, %.1f ns passed through\n", upscaling_ns, passed_ns);

  // 5. EASU comes back: frame 5 runs both shaders, frame 6 upscales again.
  if (!frame(5, true)) return fail("frame 5: Map on the hooked context");
  if (!taa_target_is(g, kA, "A")) return fail("frame 5: the TAA shader did not run");
  if (!display_is(g, kB, 1, "B", true)) return fail("frame 5: the EASU shader did not run");
  if (!label_shown(g)) return fail("frame 5: the FSR label was not drawn after the game's own EASU pass");
  if (label != "FSR 1.0 (game)") return fail("frame 5: the label does not name the game's FSR 1.0 for its own pass");
  if (!frame(6, true)) return fail("frame 6: Map on the hooked context");
  if (!taa_target_is(g, c_rgb, "C")) return fail("frame 6: the TAA draw was not replaced by a copy of t0");
  if (!display_is(g, kD, kFsrTolerance, "D", true)) return fail("frame 6: FSR did not replace EASU");
  if (label != version) return fail("frame 6: the label does not name the upscaler again");

  // 6. A second device installed later, which never binds the game's shaders, does not take over.
  ComPtr<ID3D11Device> other;
  ComPtr<ID3D11DeviceContext> other_ctx;
  if (FAILED(create_device(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, levels, 2, D3D11_SDK_VERSION, &other,
                           nullptr, &other_ctx)))
    return fail("a second hardware device");
  cotw::hooks::install(other.Get(), other_ctx.Get());
  // Frame 7's TAA draw files frame 6 and writes the frame-time line for frames 1 to 6.
  cotw::hooks::testing::set_timing_seconds(0.0);
  if (!frame(7, true)) return fail("frame 7: Map on the hooked context");
  if (!taa_target_is(g, c_rgb, "C")) return fail("frame 7: after a second device, the TAA draw was not a copy");
  if (!display_is(g, kD, kFsrTolerance, "D", true)) return fail("frame 7: after a second device, FSR did not run");

  // 7. The frame-time line files each frame by what drew it: frames 1 and 5 the game's FSR 1.0, frames 3 and 4 no
  //    FSR, frame 6 the mod (frame 2's interval holds FSR's start-up and may be over the 250 ms cut).
  const std::string log7 = read_log();
  const size_t timing = log7.find("last ");
  if (timing == std::string::npos) return fail("frame 7: no frame-time line in the log");
  const std::string line = log7.substr(timing, log7.find('\n', timing) - timing);
  if (line.find(" " + version + " ") == std::string::npos || line.find("the game's FSR 1.0 ") == std::string::npos ||
      line.find("no FSR (native) ") == std::string::npos || line.find("2 frames)") == std::string::npos) {
    std::fprintf(stderr, "  %s\n", line.c_str());
    return fail("frame 7: the frame-time line does not file the mod's, the game's and native frames");
  }
  std::printf("%s\n", line.c_str());
  if (line.find(", mod CPU ") == std::string::npos || line.find(" (FSR commands ") == std::string::npos ||
      line.find(" hooked calls a frame (draw ") == std::string::npos || line.find(", sampler ") == std::string::npos ||
      line.find(", map ") == std::string::npos)
    return fail("frame 7: the frame-time line lacks the mod's CPU parts or the hooked calls");

  // 8. Once its time is up, the label is gone and the whole picture is FSR's again.
  cotw::hooks::testing::hide_label_now();
  if (!frame(8, true)) return fail("frame 8: Map on the hooked context");
  if (!display_is(g, kD, kFsrTolerance, "D", false)) return fail("frame 8: the label stayed after its time");
  if (!label.empty()) return fail("frame 8: a label was drawn after its time");

  // 9. The toggle key pressed while another program is in front changes nothing; pressed with this process's window
  //    in front, it turns the mod off (the game's TAA and FSR 1.0 run) and on again.
  cotw::hooks::testing::set_toggle_input(fake_key_is_down, fake_our_window_in_front);
  g_key_down = true;
  g_our_window_in_front = false;
  if (!frame(9, true)) return fail("frame 9: Map on the hooked context");
  if (!taa_target_is(g, c_rgb, "C") || !display_is(g, kD, kFsrTolerance, "D", false) ||
      read_log().find("toggle key:") != std::string::npos)
    return fail("frame 9: the toggle key switched the mod while another program was in front");
  g_key_down = false;
  if (!frame(10, true)) return fail("frame 10: Map on the hooked context");
  //    The twin cache holds a reference to a game sampler bound while the mod upscales; turning the mod off drops it.
  ComPtr<ID3D11SamplerState> cached;
  desc = sampler_desc(-0.3f);
  if (FAILED(g.device->CreateSamplerState(&desc, &cached))) return fail("CreateSamplerState (-0.3)");
  const ULONG uncached_refs = refs(cached.Get());
  bind_and_unbind(g.ctx.Get(), cached.Get());
  if (refs(cached.Get()) <= uncached_refs) return fail("frame 10: the twin cache holds no reference to a sampler");
  g_key_down = true;
  g_our_window_in_front = true;
  if (!frame(11, true)) return fail("frame 11: Map on the hooked context");
  if (!taa_target_is(g, kA, "A") || !display_is(g, kB, 1, "B", true) ||
      read_log().find("toggle key: mod off") == std::string::npos)
    return fail("frame 11: the toggle key did not turn the mod off with its window in front");
  if (refs(cached.Get()) != uncached_refs)
    return fail("frame 11: turning the mod off left the twin cache holding the game's sampler");
  g_key_down = false;
  if (!frame(12, true)) return fail("frame 12: Map on the hooked context");
  g_key_down = true;
  if (!frame(13, true)) return fail("frame 13: Map on the hooked context");
  if (!taa_target_is(g, c_rgb, "C") || !display_is(g, kD, kFsrTolerance, "D", true) ||
      read_log().find("toggle key: mod on") == std::string::npos)
    return fail("frame 13: the toggle key did not turn the mod on again");
  g_key_down = false;
  cotw::hooks::testing::set_toggle_input(nullptr, nullptr);
  bind_and_unbind(g.ctx.Get(), cached.Get());
  if (refs(cached.Get()) <= uncached_refs) return fail("frame 13: the twin cache holds no reference to a sampler");

  // 10. Each distinct failure is logged once, a repeated one not again, and the stand-down after three failed frames
  //     names the last. Frames 14 and 15 bind no colour for EASU, frame 16 a colour of the wrong format.
  const auto broken_frame = [&](int n, ID3D11ShaderResourceView* color) {
    if (!taa_pass(g, n)) return false;
    easu_pass(g, color);
    return true;
  };
  if (!broken_frame(14, nullptr) || !broken_frame(15, nullptr) || !broken_frame(16, g.scene.Get()))
    return fail("frames 14 to 16: Map on the hooked context");
  const std::string log16 = read_log();
  const std::string unbound = "upscaling failed: EASU's input or render target is not bound\n";
  const std::string wrong_format = "upscaling failed: the colour view is not an R8G8B8A8 texture of render size\n";
  const std::string stood_down = "the upscaler failed 3 frames in a row, the last at upscaling: the colour view is not "
                                 "an R8G8B8A8 texture of render size; the game runs as without the mod\n";
  if (count_of(log16, unbound) != 1 || count_of(log16, wrong_format) != 1 || count_of(log16, stood_down) != 1) {
    std::fprintf(stderr, "%s", log16.c_str());
    return fail("frames 14 to 16: the log does not hold each failure once and a stand-down naming the last");
  }
  if (refs(cached.Get()) != uncached_refs)
    return fail("frames 14 to 16: the stand-down left the twin cache holding the game's sampler");
  cotw::hooks::testing::hide_label_now();  // the stand-down's label is wider than the corner display_is leaves out
  if (!frame(17, true)) return fail("frame 17: Map on the hooked context");
  if (!taa_target_is(g, kA, "A") || !display_is(g, kB, 1, "B", false))
    return fail("frame 17: after the stand-down, the game's TAA and FSR 1.0 did not run");

  std::printf("ok: TAA copy and FSR from frame 2, FSR label naming what drew each frame until its time is up, real "
              "TAA after a frame without EASU, frame times filed by mode, sampler twin -1.58 bound only while "
              "upscaling (also after a twin or a sampler came later), a second device does not take over, the toggle "
              "key only with the game in front, each distinct failure logged once and named at the stand-down\n");
  return 0;
}
