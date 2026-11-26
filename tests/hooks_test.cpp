// Creates a software (WARP) device through the built d3d11.dll, whose hooks then sit in the device's and context's
// function tables, and checks that ordinary rendering still works through them: draws, constant buffer Map/Unmap,
// sampler creation (the game's bias kept, a sharper twin attached) and a deferred context.
// Run: hooks_test <path to the built d3d11.dll>
#include <windows.h>

#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>

#include "hooks_testing.h"

#pragma comment(lib, "d3dcompiler.lib")

using Microsoft::WRL::ComPtr;

namespace {

constexpr UINT kSize = 4;

int fail(const char* what) {
  std::fprintf(stderr, "FAIL: %s\n", what);
  return 1;
}

const char kShaders[] = R"(
cbuffer Colour : register(b0) { float4 colour; };
float4 vs(uint id : SV_VertexID) : SV_Position {
  float2 uv = float2((id << 1) & 2, id & 2);
  return float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
}
float4 ps_red() : SV_Target { return float4(1, 0, 0, 1); }
float4 ps_cb() : SV_Target { return colour; }
)";

ComPtr<ID3DBlob> compile(const char* entry, const char* target) {
  ComPtr<ID3DBlob> code, errors;
  if (FAILED(D3DCompile(kShaders, sizeof kShaders - 1, "hooks_test", nullptr, nullptr, entry, target, 0, 0, &code,
                        &errors))) {
    std::fprintf(stderr, "%s\n", errors ? static_cast<const char*>(errors->GetBufferPointer()) : entry);
    return nullptr;
  }
  return code;
}

struct Gpu {
  ComPtr<ID3D11Device> device;
  ComPtr<ID3D11DeviceContext> ctx;
  ComPtr<ID3D11Texture2D> target, staging;
  ComPtr<ID3D11RenderTargetView> rtv;
  ComPtr<ID3D11VertexShader> vs;
  ComPtr<ID3D11PixelShader> ps_red, ps_cb;
  ComPtr<ID3D11Buffer> cb;
};

void setup_draw(ID3D11DeviceContext* c, Gpu& g, ID3D11PixelShader* ps) {
  const float clear[4] = {0, 0, 0, 0};
  c->ClearRenderTargetView(g.rtv.Get(), clear);
  c->OMSetRenderTargets(1, g.rtv.GetAddressOf(), nullptr);
  D3D11_VIEWPORT vp{0, 0, kSize, kSize, 0, 1};
  c->RSSetViewports(1, &vp);
  c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  c->VSSetShader(g.vs.Get(), nullptr, 0);
  c->PSSetShader(ps, nullptr, 0);
  c->PSSetConstantBuffers(0, 1, g.cb.GetAddressOf());
}

bool write_colour(ID3D11DeviceContext* c, Gpu& g, const float rgba[4]) {
  D3D11_MAPPED_SUBRESOURCE m{};
  if (FAILED(c->Map(g.cb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return false;
  std::memcpy(m.pData, rgba, 16);
  c->Unmap(g.cb.Get(), 0);
  return true;
}

// Every pixel of the target, read back, matches `rgba` (8-bit, within 1).
bool target_is(Gpu& g, const unsigned char rgba[4]) {
  g.ctx->CopyResource(g.staging.Get(), g.target.Get());
  D3D11_MAPPED_SUBRESOURCE m{};
  if (FAILED(g.ctx->Map(g.staging.Get(), 0, D3D11_MAP_READ, 0, &m))) return false;
  bool ok = true;
  for (UINT y = 0; y < kSize; ++y) {
    const auto* row = static_cast<const unsigned char*>(m.pData) + y * m.RowPitch;
    for (UINT i = 0; i < kSize * 4; ++i) ok = ok && std::abs(row[i] - rgba[i % 4]) <= 1;
  }
  g.ctx->Unmap(g.staging.Get(), 0);
  return ok;
}

float bias_of(ID3D11SamplerState* s) {
  D3D11_SAMPLER_DESC desc{};
  s->GetDesc(&desc);
  return desc.MipLODBias;
}

struct Biases {
  float bias = NAN;  // the created sampler's
  float twin = NAN;  // its sharper twin's; NAN when it has none
};

Biases sampler_biases(ID3D11Device* device, float bias) {
  D3D11_SAMPLER_DESC desc{};
  desc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
  desc.AddressU = desc.AddressV = desc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
  desc.MipLODBias = bias;
  desc.MaxAnisotropy = 1;
  desc.ComparisonFunc = D3D11_COMPARISON_NEVER;
  desc.MaxLOD = D3D11_FLOAT32_MAX;
  ComPtr<ID3D11SamplerState> s;
  Biases out;
  if (FAILED(device->CreateSamplerState(&desc, &s))) return out;
  out.bias = bias_of(s.Get());
  IUnknown* raw = nullptr;
  UINT size = sizeof raw;
  if (SUCCEEDED(s->GetPrivateData(cotw::hooks::testing::kSharperSampler, &size, &raw)) && raw) {
    ComPtr<ID3D11SamplerState> twin;
    if (SUCCEEDED(raw->QueryInterface(IID_PPV_ARGS(&twin)))) out.twin = bias_of(twin.Get());
    raw->Release();  // GetPrivateData added a reference
  }
  return out;
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
  if (argc != 2) return fail("usage: hooks_test <d3d11.dll>");
  wchar_t full[MAX_PATH];
  if (!GetFullPathNameW(argv[1], MAX_PATH, full, nullptr)) return fail("bad path");
  const std::wstring dll = full;
  const std::wstring log = dll.substr(0, dll.find_last_of(L"\\/") + 1) + L"cotw-fsr.log";

  HMODULE mod = LoadLibraryW(dll.c_str());
  if (!mod) return fail("the mod DLL does not load");
  auto create = reinterpret_cast<PFN_D3D11_CREATE_DEVICE>(GetProcAddress(mod, "D3D11CreateDevice"));
  if (!create) return fail("D3D11CreateDevice is not exported");

  Gpu g;
  if (FAILED(create(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &g.device, nullptr,
                    &g.ctx)))
    return fail("no device through the mod");
  {
    std::ifstream in(log);
    std::stringstream text;
    text << in.rdbuf();
    if (text.str().find("settings:") == std::string::npos) return fail("the hooks were not installed");
  }

  D3D11_TEXTURE2D_DESC td{kSize, kSize, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT,
                          D3D11_BIND_RENDER_TARGET, 0, 0};
  if (FAILED(g.device->CreateTexture2D(&td, nullptr, &g.target))) return fail("render target");
  td.Usage = D3D11_USAGE_STAGING;
  td.BindFlags = 0;
  td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  if (FAILED(g.device->CreateTexture2D(&td, nullptr, &g.staging))) return fail("staging texture");
  if (FAILED(g.device->CreateRenderTargetView(g.target.Get(), nullptr, &g.rtv))) return fail("render target view");
  D3D11_BUFFER_DESC bd{16, D3D11_USAGE_DYNAMIC, D3D11_BIND_CONSTANT_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0};
  if (FAILED(g.device->CreateBuffer(&bd, nullptr, &g.cb))) return fail("constant buffer");

  ComPtr<ID3DBlob> vs = compile("vs", "vs_5_0"), red = compile("ps_red", "ps_5_0"), cb = compile("ps_cb", "ps_5_0");
  if (!vs || !red || !cb) return fail("the test shaders do not compile");
  if (FAILED(g.device->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, &g.vs)) ||
      FAILED(g.device->CreatePixelShader(red->GetBufferPointer(), red->GetBufferSize(), nullptr, &g.ps_red)) ||
      FAILED(g.device->CreatePixelShader(cb->GetBufferPointer(), cb->GetBufferSize(), nullptr, &g.ps_cb)))
    return fail("shader creation through the hooked device");

  // (a) A plain draw.
  setup_draw(g.ctx.Get(), g, g.ps_red.Get());
  g.ctx->Draw(3, 0);
  const unsigned char want_red[4] = {255, 0, 0, 255};
  if (!target_is(g, want_red)) return fail("a draw through the hooked context gives the wrong colour");

  // (b) Constants written with Map/Unmap reach the shader.
  const float colour[4] = {0.25f, 0.5f, 0.75f, 1.0f};
  const unsigned char want_colour[4] = {64, 128, 191, 255};
  setup_draw(g.ctx.Get(), g, g.ps_cb.Get());
  if (!write_colour(g.ctx.Get(), g, colour)) return fail("Map on the hooked context");
  g.ctx->Draw(3, 0);
  if (!target_is(g, want_colour)) return fail("constants written through Map/Unmap do not reach the shader");

  // (c) A negative mip bias is kept, with a twin carrying the default offset of -1; zero stays and has no twin.
  const Biases scene = sampler_biases(g.device.Get(), -0.58f);
  if (!(std::fabs(scene.bias - -0.58f) < 1e-4f)) {
    std::fprintf(stderr, "bias -0.58 came back as %g\n", scene.bias);
    return fail("a scene sampler's own mip bias was changed");
  }
  if (!(std::fabs(scene.twin - -1.58f) < 1e-4f)) {
    std::fprintf(stderr, "the twin of bias -0.58 has %g\n", scene.twin);
    return fail("a scene sampler has no sharper twin at -1.58");
  }
  const Biases flat = sampler_biases(g.device.Get(), 0.0f);
  if (flat.bias != 0.0f) return fail("a sampler with no bias was changed");
  if (!std::isnan(flat.twin)) return fail("a sampler with no bias has a twin");

  // (d) A deferred context records and executes.
  ComPtr<ID3D11DeviceContext> deferred;
  if (FAILED(g.device->CreateDeferredContext(0, &deferred))) return fail("deferred context");
  const float other[4] = {0.0f, 1.0f, 0.0f, 1.0f};
  const unsigned char want_other[4] = {0, 255, 0, 255};
  setup_draw(deferred.Get(), g, g.ps_cb.Get());
  if (!write_colour(deferred.Get(), g, other)) return fail("Map on the deferred context");
  deferred->Draw(3, 0);
  ComPtr<ID3D11CommandList> list;
  if (FAILED(deferred->FinishCommandList(FALSE, &list))) return fail("FinishCommandList");
  g.ctx->ExecuteCommandList(list.Get(), FALSE);
  if (!target_is(g, want_other)) return fail("a deferred context's draw gives the wrong colour");

  std::printf("ok: draws, Map/Unmap, mip bias %.2f with a %.2f twin and a deferred context work through the hooks\n",
              scene.bias, scene.twin);
  return 0;
}
