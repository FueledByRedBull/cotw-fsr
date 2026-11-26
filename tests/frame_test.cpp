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

void easu_pass(Gpu& g) {
  ID3D11DeviceContext* c = g.ctx.Get();
  ID3D11ShaderResourceView* none[4] = {};
  c->PSSetShaderResources(0, 4, none);
  ID3D11RenderTargetView* rtv = g.display_rtv.Get();
  c->OMSetRenderTargets(1, &rtv, nullptr);
  D3D11_VIEWPORT vp{0, 0, kDisplayW, kDisplayH, 0, 1};
  c->RSSetViewports(1, &vp);
  c->PSSetShaderResources(0, 1, g.color.GetAddressOf());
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

bool close_to(float a, float b) { return std::fabs(a - b) < 1e-4f; }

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

  const float c_rgb[3] = {kC[0], kC[1], kC[2]};
  auto frame = [&](int n, bool with_easu) {
    if (!taa_pass(g, n)) return false;
    if (with_easu) easu_pass(g);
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

  // 4. A frame without EASU (the game's FSR off): the next frame's TAA runs the real shader, and the game's own
  //    sampler is bound again.
  if (!frame(3, false)) return fail("frame 3: Map on the hooked context");
  if (!frame(4, false)) return fail("frame 4: Map on the hooked context");
  if (!taa_target_is(g, kA, "A")) return fail("frame 4: after a frame without EASU, the TAA shader did not run");
  if (bind_sampler(g.ctx.Get(), scene_sampler.Get()) != scene_sampler)
    return fail("while not upscaling, PSSetSamplers did not bind the game's sampler");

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

  // 8. Once its time is up, the label is gone and the whole picture is FSR's again.
  cotw::hooks::testing::hide_label_now();
  if (!frame(8, true)) return fail("frame 8: Map on the hooked context");
  if (!display_is(g, kD, kFsrTolerance, "D", false)) return fail("frame 8: the label stayed after its time");
  if (!label.empty()) return fail("frame 8: a label was drawn after its time");

  std::printf("ok: TAA copy and FSR from frame 2, FSR label naming what drew each frame until its time is up, real "
              "TAA after a frame without EASU, frame times filed by mode, sampler twin -1.58 bound only while "
              "upscaling, a second device does not take over\n");
  return 0;
}
