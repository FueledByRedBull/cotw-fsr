// Runs the upscaler on the machine's graphics card with game-like textures: reversed-Z D32S8 depth, R16G16_FLOAT
// velocity, an R8G8B8A8 colour and a 2x (and a 1.5x) typeless output. Checks that the output comes back as
// the input colour, that capture_scene leaves the compute state alone, that the FSR 3 choice gives FSR 3.1, that the
// video memory FSR reports is logged, and that AMD's own debug checker finds nothing to say about the mod's inputs
// beyond an allow-list. On both providers: flat colours within 1 of 255. On FSR 3: a gradient without banding, and
// sub-pixel stripes whose mean linear light survives (FSR filtering linear light, not gamma-encoded values). A wrong
// guess of the provider's version, both ways, makes the first context once more. Prints the GPU time at the game's
// two real sizes.
// Exits 77 (skipped) only when there is no DirectX 12 graphics card.
#include <windows.h>

#include <d3d11.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "config.h"
#include "depth_copy_cs.h"
#include "frame_math.h"
#include "upscaler.h"
#include "upscaler_testing.h"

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
  ComPtr<ID3D11Texture2D> color_tex, output, readback;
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
  if (FAILED(dev->CreateTexture2D(&d, &init, &s.color_tex))) return false;
  srv.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
  if (FAILED(dev->CreateShaderResourceView(s.color_tex.Get(), &srv, &s.color))) return false;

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

size_t count_in(const std::string& text, const std::string& needle) {
  size_t n = 0;
  for (size_t at = text.find(needle); at != std::string::npos; at = text.find(needle, at + 1)) ++n;
  return n;
}

// If the SDK reported the upscaler's video memory, it is above zero and the log line has its figure in whole MB.
// `seen` is how many such lines the log held at the last call: a new context must add one.
std::string check_video_memory(cotw::Upscaler& up, const Scene& s, size_t& seen) {
  const auto bytes = cotw::upscaler_testing::last_video_memory_bytes();
  if (!bytes) {
    std::printf("  video memory at %ux%u: the SDK gave no figure\n", s.rw, s.rh);
    return {};
  }
  std::printf("  video memory at %ux%u -> %ux%u: %llu bytes\n", s.rw, s.rh, s.dw, s.dh,
              static_cast<unsigned long long>(*bytes));
  if (*bytes == 0) return "the SDK reported zero bytes of video memory";
  const std::string line = "upscaler: " + up.version_name() + " uses " +
                           std::to_string((*bytes + (1ull << 19)) >> 20) + " MB of video memory";
  const std::string log = read_log();
  const size_t now = count_in(log, " MB of video memory");
  if (log.find(line) == std::string::npos || now <= seen) return "the log has no \"" + line + "\" for the new context";
  seen = now;
  return {};
}

float halton(unsigned index, unsigned base) {
  float f = 1.0f, r = 0.0f;
  for (unsigned i = index; i > 0; i /= base) {
    f /= static_cast<float>(base);
    r += f * static_cast<float>(i % base);
  }
  return r;
}

// Frame `i` the way the mod feeds FSR (hooks.cpp): Halton (2,3) jitter from the TAA constants through the mod's own
// conversion, the game's depth range, a 60 degree vertical field of view, the frame time in ms, reset on frame 0.
cotw::UpscaleParams game_frame(const Scene& s, int i) {
  const unsigned phase = static_cast<unsigned>(i) % 16 + 1;
  const cotw::math::Float2 jitter =
      cotw::math::fsr_jitter((halton(phase, 2) - 0.5f) * 2.0f, (halton(phase, 3) - 0.5f) * 2.0f, false);
  cotw::UpscaleParams p{};
  p.render_width = s.rw;
  p.render_height = s.rh;
  p.display_width = s.dw;
  p.display_height = s.dh;
  p.jitter_x = jitter.x;
  p.jitter_y = jitter.y;
  p.near_m = 0.01f;
  p.far_m = 40000.0f;
  p.fov_y_rad = 1.04719755f;
  p.frame_ms = 16.7f;
  p.reset = i == 0;
  return p;
}

// `contexts_made`, when given, counts the upscales that made the FSR context, which the hooks leave out of the mod
// CPU total.
std::string play_like_the_game(cotw::Upscaler& up, ID3D11DeviceContext* ctx, Scene& s, int frames, int& done,
                               unsigned* contexts_made = nullptr) {
  std::string why;
  for (int i = 0; i < frames; ++i, ++done) {
    if (!up.capture_scene(ctx, s.depth.Get(), s.velocity.Get(), s.rw, s.rh, why)) return "capture_scene: " + why;
    if (!up.upscale(ctx, s.color.Get(), s.output_rtv.Get(), game_frame(s, i), why)) return "upscale: " + why;
    if (contexts_made && up.made_context()) ++*contexts_made;
  }
  return {};
}

// Timing never waits for the GPU, so this polls for up to a second until both kinds of time are in and a poll adds
// nothing more.
cotw::Upscaler::GpuTime drain_gpu_time(cotw::Upscaler& up, ID3D11DeviceContext* ctx) {
  ctx->Flush();
  cotw::Upscaler::GpuTime gpu{};
  for (int i = 0; i < 100; ++i) {
    const cotw::Upscaler::GpuTime t = up.take_gpu_time();
    gpu.ms += t.ms;
    gpu.frames += t.frames;
    gpu.span_ms += t.span_ms;
    gpu.span_frames += t.span_frames;
    if (gpu.frames && gpu.span_frames && !t.frames && !t.span_frames) break;
    Sleep(10);
  }
  return gpu;
}

// The mean GPU times at the game's two real sizes, for the report: no pass or fail on time. Also checks the video
// memory line of each new context.
std::string print_gpu_time(const char* label, const cotw::Config& cfg, ID3D11Device* dev, ID3D11DeviceContext* ctx,
                           size_t& memory_lines) {
  constexpr int kFrames = 240;
  std::string why;
  auto up = cotw::Upscaler::create(dev, cfg, why);
  if (!up) return "create: " + why;
  for (const auto [rw, rh, dw, dh] : {std::array{1715u, 964u, 2560u, 1440u}, std::array{1132u, 637u, 1920u, 1080u}}) {
    Scene s{rw, rh, dw, dh, {120, 140, 90, 255}};
    if (!make_scene(dev, ctx, s)) return "cannot make the game-like textures";
    int done = 0;
    unsigned contexts_made = 0;
    std::string err = play_like_the_game(*up, ctx, s, kFrames, done, &contexts_made);
    if (!err.empty()) return err;
    const cotw::Upscaler::GpuTime gpu = drain_gpu_time(*up, ctx);
    std::printf("%s, %s, %ux%u -> %ux%u, %d frames: FSR on the GPU %.3f ms (%u frames), with the hand-over %.3f ms "
                "(%u frames)\n",
                label, up->version_name().c_str(), rw, rh, dw, dh, kFrames, gpu.frames ? gpu.ms / gpu.frames : 0.0,
                gpu.frames, gpu.span_frames ? gpu.span_ms / gpu.span_frames : 0.0, gpu.span_frames);
    const cotw::CpuParts cpu = up->take_cpu_time();
    const double n = cpu.frames ? cpu.frames : 1;
    std::printf("  mod CPU in the upscaler a frame: FSR commands %.3f ms, flush %.3f ms, submit %.3f ms, waiting for "
                "the GPU %.3f ms (%u frames)\n",
                cpu.commands_ms / n, cpu.flush_ms / n, cpu.submit_ms / n, cpu.wait_ms / n, cpu.frames);
    // The upscale that made the context (the first at each size) is left out.
    if (cpu.frames != static_cast<unsigned>(kFrames) - 1 || !(cpu.commands_ms > 0.0) || cpu.flush_ms < 0.0 ||
        cpu.submit_ms < 0.0 || cpu.wait_ms < 0.0)
      return "the upscaler's CPU time did not come back for every frame after the first";
    // The parts and the hooks' total (every upscale for which made_context is false) cover the same upscales.
    if (contexts_made != 1 || cpu.frames != static_cast<unsigned>(kFrames) - contexts_made)
      return "the upscales left out of the CPU parts are not the one that made_context reports";
    if (up->take_cpu_time().frames != 0) return "the CPU times were not cleared once taken";
    err = check_video_memory(*up, s, memory_lines);
    if (!err.empty()) return err;
  }
  return {};
}

double srgb_to_linear(double v) { return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4); }

// The output as tightly packed RGBA bytes, display size.
bool read_output(ID3D11DeviceContext* ctx, Scene& s, std::vector<unsigned char>& rgba) {
  ctx->CopyResource(s.readback.Get(), s.output.Get());
  D3D11_MAPPED_SUBRESOURCE map{};
  if (FAILED(ctx->Map(s.readback.Get(), 0, D3D11_MAP_READ, 0, &map))) return false;
  rgba.resize(static_cast<size_t>(s.dw) * s.dh * 4);
  for (unsigned y = 0; y < s.dh; ++y)
    std::memcpy(&rgba[static_cast<size_t>(y) * s.dw * 4],
                static_cast<const unsigned char*>(map.pData) + y * map.RowPitch, s.dw * 4);
  ctx->Unmap(s.readback.Get(), 0);
  return true;
}

// Plays `frames` game-like frames of a static grey scene that varies along x only: `shade(at)` is the 8-bit grey at
// render-pixel position `at`, sampled at each pixel centre moved by that frame's jitter, so a pixel's coverage only
// shows across frames. `after(i, row)` sees the row just fed in, after that frame's upscale.
template <class Shade, class After>
std::string play_static(cotw::Upscaler& up, ID3D11DeviceContext* ctx, Scene& s, int frames, Shade shade,
                        After after) {
  std::string why;
  std::vector<unsigned char> row(s.rw);
  std::vector<unsigned> pixels(s.rw * s.rh);
  for (int i = 0; i < frames; ++i) {
    const cotw::UpscaleParams p = game_frame(s, i);
    for (unsigned x = 0; x < s.rw; ++x) {
      row[x] = shade(static_cast<float>(x) + 0.5f - p.jitter_x);
      for (unsigned y = 0; y < s.rh; ++y) pixels[y * s.rw + x] = row[x] * 0x010101u | 0xFF000000u;
    }
    ctx->UpdateSubresource(s.color_tex.Get(), 0, nullptr, pixels.data(), s.rw * 4, 0);
    if (!up.capture_scene(ctx, s.depth.Get(), s.velocity.Get(), s.rw, s.rh, why)) return "capture_scene: " + why;
    if (!up.upscale(ctx, s.color.Get(), s.output_rtv.Get(), p, why)) return "upscale: " + why;
    why = after(i, row);
    if (!why.empty()) return why;
  }
  return {};
}

// Black and white vertical stripes `period` render pixels apart, half white. Over the last jitter cycle of a long run,
// gives the mean linear light of the output and of the samples fed in. FSR averaging gamma-encoded values makes the
// first darker than the second.
std::string stripes(cotw::Upscaler& up, ID3D11DeviceContext* ctx, Scene& s, float period, double& out_linear,
                    double& in_linear) {
  constexpr int kFrames = 128, kCycle = 16;
  double out_sum = 0.0, in_sum = 0.0;
  std::vector<unsigned char> rgba;
  const auto shade = [period](float at) -> unsigned char {
    const float phase = at / period;
    return phase - std::floor(phase) < 0.5f ? 255 : 0;
  };
  const auto after = [&](int i, const std::vector<unsigned char>& row) -> std::string {
    if (i < kFrames - kCycle) return {};
    double in = 0.0, out = 0.0;
    for (unsigned char v : row) in += srgb_to_linear(v / 255.0);
    if (!read_output(ctx, s, rgba)) return "cannot read the output back";
    for (size_t c = 0; c < rgba.size(); ++c)
      if (c % 4 != 3) out += srgb_to_linear(rgba[c] / 255.0);
    in_sum += in / static_cast<double>(row.size());
    out_sum += out / (3.0 * s.dw * s.dh);
    return {};
  };
  std::string err = play_static(up, ctx, s, kFrames, shade, after);
  out_linear = out_sum / kCycle;
  in_linear = in_sum / kCycle;
  return err;
}

// The stripe period and scene (1.5x, close to the game's 1715 -> 2560) where the old FSR 3 path, which averaged
// gamma-encoded colour, was furthest from the samples' mean: out 0.167 against 0.480, and 0.434 with linear colour.
constexpr float kStripePeriod = 0.75f;
constexpr double kStripeTolerance = 0.10;

// A grey ramp across the render width, gentle enough that the input never steps by more than one 8-bit code. The
// output's rows must rise without a dip and with no step bigger than the input's, or the 8-bit encode has banded
// (an R11G11B10 linear output fails here). Wants a wide scene: at 320 pixels a code is barely wider than a pixel, and
// FSR 3's own reconstruction of the jittered 8-bit samples then skips the odd code on either colour path.
std::string gradient(cotw::Upscaler& up, ID3D11DeviceContext* ctx, Scene& s) {
  int in_step = 0;
  const auto shade = [&s](float at) -> unsigned char {
    return static_cast<unsigned char>(std::lround(std::clamp(at / static_cast<float>(s.rw), 0.0f, 1.0f) * 255.0f));
  };
  const auto after = [&in_step](int, const std::vector<unsigned char>& row) -> std::string {
    for (size_t x = 1; x < row.size(); ++x) in_step = std::max(in_step, row[x] - row[x - 1]);
    return {};
  };
  std::string err = play_static(up, ctx, s, 64, shade, after);
  if (!err.empty()) return err;
  std::vector<unsigned char> rgba;
  if (!read_output(ctx, s, rgba)) return "cannot read the output back";
  int out_step = 0, dip = 0;
  for (unsigned y = 0; y < s.dh; ++y)
    for (unsigned x = 1; x < s.dw; ++x)
      for (unsigned c = 0; c < 3; ++c) {
        const size_t at = (static_cast<size_t>(y) * s.dw + x) * 4 + c;
        const int step = rgba[at] - rgba[at - 4];
        out_step = std::max(out_step, step);
        dip = std::min(dip, step);
      }
  std::printf("  gradient %ux%u -> %ux%u: biggest step in %d, out %d; biggest dip out %d\n", s.rw, s.rh, s.dw, s.dh,
              in_step, out_step, -dip);
  if (dip < 0) return "the upscaled gradient is not monotonic";
  if (out_step > in_step) return "the upscaled gradient has a step bigger than the input's (banding)";
  return {};
}

// Puts the scene's own colour back into its colour texture.
void fill_flat(ID3D11DeviceContext* ctx, Scene& s) {
  const unsigned packed = s.rgba[0] | s.rgba[1] << 8 | s.rgba[2] << 16 | static_cast<unsigned>(s.rgba[3]) << 24;
  std::vector<unsigned> pixels(s.rw * s.rh, packed);
  ctx->UpdateSubresource(s.color_tex.Get(), 0, nullptr, pixels.data(), s.rw * 4, 0);
}

// Flat greys and mixed colours come back within 1 of 255.
std::string flat_colours(cotw::Upscaler& up, ID3D11DeviceContext* ctx, ComputeState& state, Scene& s) {
  std::vector<std::array<unsigned char, 3>> colours;
  for (const unsigned char v : std::initializer_list<unsigned char>{0, 1, 2, 5, 16, 64, 128, 200, 254, 255})
    colours.push_back({v, v, v});
  colours.push_back({200, 120, 40});
  colours.push_back({1, 128, 254});
  for (const auto& c : colours) {
    std::copy(c.begin(), c.end(), s.rgba);
    fill_flat(ctx, s);
    std::string err = run(up, ctx, state, s, 10, 1);
    if (!err.empty()) return err;
  }
  return {};
}

// What the linear path's 16-bit float output costs at a display size, on this card.
UINT64 linear_output_bytes(ID3D12Device* dev, unsigned w, unsigned h) {
  D3D12_RESOURCE_DESC d{};
  d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
  d.Width = w;
  d.Height = h;
  d.DepthOrArraySize = 1;
  d.MipLevels = 1;
  d.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
  d.SampleDesc.Count = 1;
  d.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
  return dev->GetResourceAllocationInfo(0, 1, &d).SizeInBytes;
}

constexpr char kRemade[] = "not the predicted kind; making its context again";

struct AllowedMessage {
  const wchar_t* part;  // a stable part of the text
  const char* why;
};

// Everything else AMD's checker says is a failure.
const AllowedMessage kAllowed[] = {
    {L"cameraNear value is very low",
     "the game's near plane really is 1 cm; another value would break depth reconstruction"},
};

// Runs AMD's debug checker over `frames` frames of the mod's real inputs and prints every message with its count.
std::string check_sdk_messages(const char* label, const cotw::Config& cfg, ID3D11Device* dev, ID3D11DeviceContext* ctx,
                               Scene& s, int frames) {
  namespace testing = cotw::upscaler_testing;
  std::string why;
  testing::set_debug_checking(true);
  std::string err;
  int done = 0;
  {
    auto up = cotw::Upscaler::create(dev, cfg, why);
    if (!up) err = "create: " + why;
    else err = play_like_the_game(*up, ctx, s, frames, done);
    if (up) std::printf("%s with the debug checker: %s\n", label, up->version_name().c_str());
  }
  testing::set_debug_checking(false);

  std::map<std::pair<std::uint32_t, std::wstring>, int> counts;
  for (const auto& m : testing::take_messages()) ++counts[{m.type, m.text}];
  std::string unexpected;
  for (const auto& [key, n] : counts) {
    const char* allowed = nullptr;
    for (const auto& a : kAllowed)
      if (key.second.find(a.part) != std::wstring::npos) allowed = a.why;
    std::printf("  %s x%d in %d frames (%s): %ls\n", key.first == 0 ? "error" : "warning", n, done,
                allowed ? allowed : "NOT ALLOWED", key.second.c_str());
    if (!allowed && unexpected.empty())
      for (wchar_t c : key.second) unexpected += c < 128 ? static_cast<char>(c) : '?';
  }
  if (counts.empty()) std::printf("  no messages in %d frames\n", done);
  if (!err.empty()) return err;
  if (!unexpected.empty()) return "an SDK message that is not on the allow-list: " + unexpected;
  return {};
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
  size_t memory_lines = 0;
  {
    cotw::Config cfg;
    auto up = cotw::Upscaler::create(dev.Get(), cfg, why);
    if (!up) return fail("create (auto): " + why);
    std::string err = run(*up, ctx.Get(), state, twice, 10, tolerance);
    if (!err.empty()) return fail("auto: " + err);
    std::printf("auto: %s\n", up->version_name().c_str());
    if (up->version_name().rfind("FSR ", 0) != 0) return fail("the version name does not start with \"FSR \"");
    if (read_log().find(up->version_name()) == std::string::npos) return fail("the chosen version was not logged");
    const cotw::Upscaler::GpuTime gpu = drain_gpu_time(*up, ctx.Get());
    std::printf("FSR on the GPU: %.3f ms over %u frames; with the hand-over %.3f ms over %u frames\n",
                gpu.frames ? gpu.ms / gpu.frames : 0.0, gpu.frames,
                gpu.span_frames ? gpu.span_ms / gpu.span_frames : 0.0, gpu.span_frames);
    if (gpu.frames == 0 || !(gpu.ms > 0.0)) return fail("no FSR GPU time came back after 10 upscales");
    if (gpu.span_frames == 0 || !(gpu.span_ms > 0.0)) return fail("no hand-over time came back after 10 upscales");
    const cotw::Upscaler::GpuTime again = up->take_gpu_time();
    if (again.frames != 0 || again.span_frames != 0) return fail("the GPU times were not cleared once taken");
    err = check_video_memory(*up, twice, memory_lines);
    if (!err.empty()) return fail("auto: " + err);
    err = run(*up, ctx.Get(), state, quality, 5, tolerance);
    if (!err.empty()) return fail("auto, after a size change: " + err);
    err = check_video_memory(*up, quality, memory_lines);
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
    err = check_video_memory(*up, twice, memory_lines);
    if (!err.empty()) return fail("fsr3: " + err);
  }
  {
    cotw::Config cfg;
    std::string err = check_sdk_messages("auto", cfg, dev.Get(), ctx.Get(), twice, 32);
    if (!err.empty()) return fail("auto: " + err);
    cfg.upscaler = cotw::UpscalerChoice::Fsr3;
    err = check_sdk_messages("fsr3", cfg, dev.Get(), ctx.Get(), twice, 32);
    if (!err.empty()) return fail("fsr3: " + err);
  }
  for (const auto choice : {cotw::UpscalerChoice::Auto, cotw::UpscalerChoice::Fsr3}) {
    cotw::Config cfg;
    cfg.upscaler = choice;
    const bool fsr3 = choice == cotw::UpscalerChoice::Fsr3;
    const std::string label = fsr3 ? "fsr3" : "auto";
    const size_t remade = count_in(read_log(), kRemade);
    auto up = cotw::Upscaler::create(dev.Get(), cfg, why);
    if (!up) return fail("create (" + label + "): " + why);
    std::string err = flat_colours(*up, ctx.Get(), state, twice);
    if (!err.empty()) return fail(label + ", flat colours: " + err);
    std::printf("%s: %s, its context %s\n", label.c_str(), up->version_name().c_str(),
                count_in(read_log(), kRemade) > remade ? "made twice: the prediction was wrong" : "made once");
    if (fsr3) {
      Scene wide{1132, 637, 1920, 1080, {0, 0, 0, 255}};
      if (!make_scene(dev.Get(), ctx.Get(), wide)) return fail("cannot make the game-like textures");
      err = gradient(*up, ctx.Get(), wide);
      if (!err.empty()) return fail(label + ": " + err);
    }
    double out_linear = 0.0, in_linear = 0.0;
    err = stripes(*up, ctx.Get(), quality, kStripePeriod, out_linear, in_linear);
    if (!err.empty()) return fail(label + ", stripes: " + err);
    std::printf("  stripes every %.2f px at %ux%u -> %ux%u: mean linear light out %.4f, fed in %.4f\n", kStripePeriod,
                quality.rw, quality.rh, quality.dw, quality.dh, out_linear, in_linear);
    if (fsr3 && std::abs(out_linear - in_linear) > kStripeTolerance)
      return fail("fsr3: the stripes' mean linear light is off by more than " + std::to_string(kStripeTolerance) +
                  ": FSR 3 is averaging gamma-encoded colour");
    up.reset();
    err = print_gpu_time(label.c_str(), cfg, dev.Get(), ctx.Get(), memory_lines);
    if (!err.empty()) return fail(label + ": " + err);
  }
  {
    ComPtr<ID3D12Device> dev12;
    if (FAILED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&dev12))))
      return fail("D3D12CreateDevice on that card");
    std::printf("the linear output adds %llu bytes at 2560x1440 and %llu bytes at 1920x1080\n",
                static_cast<unsigned long long>(linear_output_bytes(dev12.Get(), 2560, 1440)),
                static_cast<unsigned long long>(linear_output_bytes(dev12.Get(), 1920, 1080)));
  }
  // A wrong prediction both ways: the first context is made once more with the right flags, with one log line, and
  // a later size change makes no extra one.
  for (const auto [choice, predicted] :
       {std::pair{cotw::UpscalerChoice::Fsr3, 4u}, std::pair{cotw::UpscalerChoice::Auto, 3u}}) {
    cotw::Config cfg;
    cfg.upscaler = choice;
    const std::string label = std::string(choice == cotw::UpscalerChoice::Fsr3 ? "fsr3" : "auto") +
                              " predicted as FSR " + std::to_string(predicted);
    const size_t remade = count_in(read_log(), kRemade);
    cotw::upscaler_testing::force_predicted_major(predicted);
    auto up = cotw::Upscaler::create(dev.Get(), cfg, why);
    cotw::upscaler_testing::force_predicted_major(std::nullopt);
    if (!up) return fail("create (" + label + "): " + why);
    std::string err = flat_colours(*up, ctx.Get(), state, twice);
    if (!err.empty()) return fail(label + ", flat colours: " + err);
    fill_flat(ctx.Get(), quality);
    err = run(*up, ctx.Get(), state, quality, 5, 1);
    if (!err.empty()) return fail(label + ", after a size change: " + err);
    const size_t lines = count_in(read_log(), kRemade) - remade;
    std::printf("%s: %s, %zu \"%s\" line(s)\n", label.c_str(), up->version_name().c_str(), lines, kRemade);
    if (lines != 1) return fail(label + ": the log should have one line saying the context was made again");
    if (choice == cotw::UpscalerChoice::Fsr3) {
      double out_linear = 0.0, in_linear = 0.0;
      err = stripes(*up, ctx.Get(), quality, kStripePeriod, out_linear, in_linear);
      if (!err.empty()) return fail(label + ", stripes: " + err);
      std::printf("  stripes: mean linear light out %.4f, fed in %.4f\n", out_linear, in_linear);
      if (std::abs(out_linear - in_linear) > kStripeTolerance)
        return fail(label + ": FSR 3 is still averaging gamma-encoded colour after the context was made again");
    }
  }
  // The major version unknown (0), as under "auto" when the versions query fails: the first context is made once
  // more if the provider takes linear colour, and the picture is right either way. Under "fsr3" a failed query is
  // fatal, so there the seam only shows that an unknown prediction is corrected.
  for (const auto choice : {cotw::UpscalerChoice::Auto, cotw::UpscalerChoice::Fsr3}) {
    cotw::Config cfg;
    cfg.upscaler = choice;
    const std::string label = std::string(choice == cotw::UpscalerChoice::Fsr3 ? "fsr3" : "auto") +
                              " predicted unknown";
    cotw::upscaler_testing::force_predicted_major(0u);
    auto up = cotw::Upscaler::create(dev.Get(), cfg, why);
    cotw::upscaler_testing::force_predicted_major(std::nullopt);
    if (!up) return fail("create (" + label + "): " + why);
    std::string err = flat_colours(*up, ctx.Get(), state, twice);
    if (!err.empty()) return fail(label + ", flat colours: " + err);
    fill_flat(ctx.Get(), quality);
    err = run(*up, ctx.Get(), state, quality, 5, 1);
    if (!err.empty()) return fail(label + ", after a size change: " + err);
    std::printf("%s: %s\n", label.c_str(), up->version_name().c_str());
    if (up->version_name().rfind("FSR 3", 0) == 0) {
      double out_linear = 0.0, in_linear = 0.0;
      err = stripes(*up, ctx.Get(), quality, kStripePeriod, out_linear, in_linear);
      if (!err.empty()) return fail(label + ", stripes: " + err);
      std::printf("  stripes: mean linear light out %.4f, fed in %.4f\n", out_linear, in_linear);
      if (std::abs(out_linear - in_linear) > kStripeTolerance)
        return fail(label + ": FSR 3 averages gamma-encoded colour after an unknown prediction");
    }
  }
  std::printf("ok\n");
  return 0;
}
