// Function-table hooks on the game's device and immediate context. They recognize the TAA and EASU passes by shader
// hash, turn the TAA resolve into a copy (so the frame keeps its jitter) and run the upscaler in place of EASU.
#include "hooks.h"

#include <windows.h>

#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <string>
#include <vector>

#include "config.h"
#include "frame_math.h"
#include "hooks_testing.h"
#include "label.h"
#include "log.h"
#include "timing.h"
#include "upscaler.h"

namespace cotw::hooks {
namespace {

using Microsoft::WRL::ComPtr;

using CreatePixelShaderFn = HRESULT(STDMETHODCALLTYPE*)(ID3D11Device*, const void*, SIZE_T, ID3D11ClassLinkage*,
                                                         ID3D11PixelShader**);
using CreateSamplerStateFn = HRESULT(STDMETHODCALLTYPE*)(ID3D11Device*, const D3D11_SAMPLER_DESC*,
                                                          ID3D11SamplerState**);
using PSSetSamplersFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, UINT, ID3D11SamplerState* const*);
using PSSetShaderFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11PixelShader*,
                                               ID3D11ClassInstance* const*, UINT);
using DrawFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, UINT, UINT);
using MapFn = HRESULT(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11Resource*, UINT, D3D11_MAP, UINT,
                                          D3D11_MAPPED_SUBRESOURCE*);
using UnmapFn = void(STDMETHODCALLTYPE*)(ID3D11DeviceContext*, ID3D11Resource*, UINT);

// Slots in the d3d11.h function tables.
constexpr int kCreatePixelShader = 15;
constexpr int kCreateSamplerState = 23;
constexpr int kPSSetShader = 9;
constexpr int kPSSetSamplers = 10;
constexpr int kDraw = 13;
constexpr int kMap = 14;
constexpr int kUnmap = 15;

constexpr int kMaxFailures = 3;
constexpr std::uint64_t kShaderCheckDraws = 50000;
constexpr UINT kCb1Bytes = 48;          // TAA cb1: 3 x float4
constexpr UINT kViewProjOffset = 464;   // Globals[29..32]
constexpr UINT kViewProjBytes = 64;
constexpr int kGlobalsWatches = 4;      // VS cb0 buffers remembered, in case the game rotates them

// Changed only by tests (hooks_testing.h), so they do not depend on the clock.
double g_timing_seconds = 10.0;  // how often the log gets a frame-time line
double g_label_seconds = 3.0;    // how long the FSR label stays after the first upscale, the toggle key or a stand-down

bool key_is_down(int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; }

// GetAsyncKeyState also sees keys pressed in other programs.
bool our_window_in_front() {
  DWORD pid = 0;
  const HWND window = GetForegroundWindow();
  return window && GetWindowThreadProcessId(window, &pid) && pid == GetCurrentProcessId();
}

// Replaced by tests (hooks_testing.h), so they press the toggle key without the real keyboard.
bool (*g_key_is_down)(int vk) = key_is_down;
bool (*g_our_window_in_front)() = our_window_in_front;

struct DeviceTable {
  void** vtbl;
  CreatePixelShaderFn create_ps;
  CreateSamplerStateFn create_sampler;
};

struct ContextTable {
  void** vtbl;
  PSSetSamplersFn ps_set_samplers;
  PSSetShaderFn ps_set_shader;
  DrawFn draw;
  MapFn map;
  UnmapFn unmap;
};

constexpr int kMaxTables = 16;  // a context's table is per object, and overlays make devices of their own
DeviceTable g_device_tables[kMaxTables];
ContextTable g_context_tables[kMaxTables];
std::atomic<int> g_device_table_count{0};
std::atomic<int> g_context_table_count{0};

template <typename T>
const T* find_table(const T (&tables)[kMaxTables], const std::atomic<int>& count, void** vtbl) {
  const int n = count.load(std::memory_order_acquire);
  for (int i = 0; i < n; ++i)
    if (tables[i].vtbl == vtbl) return &tables[i];
  return nullptr;
}

// A hook is only reached through a table it patched, so the lookup always finds one.
template <typename T>
const T& table_of(const T (&tables)[kMaxTables], const std::atomic<int>& count, void* object) {
  const T* t = find_table(tables, count, *static_cast<void***>(object));
  return t ? *t : tables[0];
}

const DeviceTable& device_table(ID3D11Device* d) { return table_of(g_device_tables, g_device_table_count, d); }
const ContextTable& context_table(ID3D11DeviceContext* c) {
  return table_of(g_context_tables, g_context_table_count, c);
}

template <typename Fn>
bool patch(void** vtbl, int index, Fn hook) {
  DWORD old = 0;
  if (!VirtualProtect(&vtbl[index], sizeof(void*), PAGE_READWRITE, &old)) return false;
  InterlockedExchangePointer(&vtbl[index], reinterpret_cast<void*>(hook));
  VirtualProtect(&vtbl[index], sizeof(void*), old, &old);
  return true;
}

// ---- Shared state (any thread) ----

enum class Kind { None, Taa, Easu };

struct Hash {
  std::uint8_t b[16];
};

constexpr Hash parse_hash(const char (&hex)[33]) {
  Hash h{};
  auto nibble = [](char c) { return c <= '9' ? c - '0' : c - 'a' + 10; };
  for (int i = 0; i < 16; ++i) h.b[i] = static_cast<std::uint8_t>(nibble(hex[2 * i]) * 16 + nibble(hex[2 * i + 1]));
  return h;
}

constexpr Hash kTaaHash = parse_hash("ba9bc3394a64d9606d6db98bb4bcf567");
constexpr Hash kEasuHash = parse_hash("ba55a2022ba58adf21bee06abc84f864");

// Created TAA and EASU shaders. Written under g_known_lock, read lock-free by PSSetShader.
struct KnownShader {
  std::atomic<ID3D11PixelShader*> ps{nullptr};
  std::atomic<Kind> kind{Kind::None};
};
constexpr int kMaxKnown = 8;
KnownShader g_known[kMaxKnown];
int g_known_next = 0;
std::mutex g_known_lock;
std::atomic<bool> g_seen_taa_ps{false};
std::atomic<bool> g_seen_easu_ps{false};

std::mutex g_install_lock;
Config g_cfg;  // written once, at the first install, before any table is patched
// The game's immediate context. The first device installed is followed; another device takes over only when its
// immediate context binds the TAA or EASU shader, so a throwaway device made by an overlay changes nothing. The
// pointer is only ever compared, never dereferenced, so it needs no reference.
std::atomic<ID3D11DeviceContext*> g_immediate{nullptr};
std::atomic<unsigned> g_generation{0};  // bumped on each switch of device; the render thread then starts over
std::atomic<bool> g_enabled{true};      // the toggle key
std::atomic<bool> g_active{true};       // false once the mod stood down for good
std::atomic<bool> g_bias_logged{false};

Kind kind_of(ID3D11PixelShader* ps) {
  if (!ps) return Kind::None;
  for (const KnownShader& k : g_known)
    if (k.ps.load(std::memory_order_acquire) == ps) return k.kind.load(std::memory_order_relaxed);
  return Kind::None;
}

void remember_kind(ID3D11PixelShader* ps, Kind kind) {
  if (kind == Kind::Taa && !g_seen_taa_ps.exchange(true)) log::write("found the game's TAA shader");
  if (kind == Kind::Easu && !g_seen_easu_ps.exchange(true)) log::write("found the game's FSR 1.0 EASU shader");
  std::lock_guard guard(g_known_lock);
  // A new shader at an address means the one that was there is gone.
  for (KnownShader& k : g_known)
    if (k.ps.load(std::memory_order_relaxed) == ps) k.ps.store(nullptr, std::memory_order_relaxed);
  if (kind == Kind::None) return;
  KnownShader& slot = g_known[g_known_next];
  g_known_next = (g_known_next + 1) % kMaxKnown;
  slot.ps.store(nullptr, std::memory_order_relaxed);
  slot.kind.store(kind, std::memory_order_relaxed);
  slot.ps.store(ps, std::memory_order_release);
}

void remember_shader(ID3D11PixelShader* ps, const void* code, SIZE_T size) {
  std::uint8_t sum[16];
  Kind kind = Kind::None;
  if (math::dxbc_checksum(code, size, sum)) {
    if (std::memcmp(sum, kTaaHash.b, 16) == 0) kind = Kind::Taa;
    if (std::memcmp(sum, kEasuHash.b, 16) == 0) kind = Kind::Easu;
  }
  remember_kind(ps, kind);
}

// ---- Render-thread state (immediate context only) ----

// A buffer whose writes are copied at Unmap. A buffer's contents at a draw are its last write before it.
struct Watch {
  ComPtr<ID3D11Buffer> buffer;  // the reference keeps another buffer from taking its address
  void* mapped = nullptr;
  bool valid = false;
  float data[16] = {};
};

// What PSSetSamplers last found for a game sampler: its twin, or none. The references keep both addresses from being
// reused for other objects while cached.
struct TwinEntry {
  ComPtr<ID3D11SamplerState> sampler;
  ComPtr<ID3D11SamplerState> twin;  // null: the sampler has no twin
};
constexpr int kTwinBits = 6;
constexpr int kTwinSlots = 1 << kTwinBits;

struct Failure {
  std::string step, why;
};
constexpr std::size_t kMaxLoggedFailures = 8;  // distinct failures logged per generation

struct State {
  unsigned generation = ~0u;
  Kind bound = Kind::None;
  // TAA cb1 is a per-draw buffer other passes map too, so only a write made while the TAA shader is bound counts.
  Watch cb1;
  Watch globals[kGlobalsWatches];  // VS cb0 at TAA (the vertex-shader Globals), ViewProj only
  int globals_next = 0;
  std::unique_ptr<Upscaler> upscaler;
  bool stood_down = false;
  bool key_down = false;
  bool force_reset = true;
  bool ever_taa_draw = false;
  bool easu_since_taa = false;  // an EASU draw came after the last TAA draw (the game's FSR is on)
  bool taa_skipped = false;
  bool upscaling = false;       // the last EASU draw was upscaled; scene samplers then get the sharper twin
  TwinEntry twins[kTwinSlots];  // indexed by a hash of the game sampler's address
  unsigned twin_epoch = 0;      // g_sampler_epoch when the twins were last emptied
  bool frame_viewproj_ok = false;
  float frame_cb1[12] = {};
  float frame_viewproj[16] = {};
  unsigned render_w = 0, render_h = 0;
  unsigned last_render_w = 0, last_render_h = 0, last_display_w = 0, last_display_h = 0;
  LONGLONG last_upscale = 0;
  LONGLONG last_taa = 0;      // a frame is the time between two TAA draws
  LONGLONG timing_start = 0;
  FrameTimes times;
  CallCounts calls;           // hooked calls since the last timing line
  LONGLONG taa_cpu = 0;       // QPC ticks the mod spent in this frame's TAA draw
  Label label;
  LONGLONG label_until = 0;   // QPC time the label hides; 0 when hidden
  bool label_failed = false;
  std::string label_shown;  // the text drawn at the last EASU pass; empty when none was
  int failures = 0;
  std::vector<Failure> failures_logged;  // at most kMaxLoggedFailures
  bool frame_skip_logged = false;
  bool version_logged = false;
  bool taa_off_logged = false;
  bool depth_fallback_logged = false;
  bool fov_fallback_logged = false;
  bool fsr_off_logged = false;
  std::uint64_t draws = 0;
  bool shader_check_done = false;
};

// Storage for an object that is built at load and never destroyed: Leaked has no destructor of its own and holds the
// object only as raw bytes, so the object's destructor never runs, not even at process exit.
template <typename T>
class Leaked {
 public:
  Leaked() { ::new (static_cast<void*>(bytes_)) T(); }
  Leaked(const Leaked&) = delete;
  Leaked& operator=(const Leaked&) = delete;
  T* operator->() { return std::launder(reinterpret_cast<T*>(bytes_)); }
  T& operator*() { return *operator->(); }

 private:
  alignas(T) unsigned char bytes_[sizeof(T)];
};

// At process exit a destructor here would run under the loader lock, after d3d11, D3D12, the driver and AMD's DLLs
// that the upscaler calls into are already shut down. Windows reclaims the state instead.
Leaked<State> g_s;

// Bumped after each sampler creation (and the twin it may get). PSSetSamplers then empties its twins before the next
// lookup, since a twin may have been attached to a sampler it cached as having none.
std::atomic<unsigned> g_sampler_epoch{0};

void sync_generation() {
  const unsigned gen = g_generation.load(std::memory_order_acquire);
  if (gen == g_s->generation) return;
  const Kind bound = g_s->bound;
  *g_s = State{};
  g_s->generation = gen;
  g_s->bound = bound;
  g_active.store(true);
}

// Releases the cached game samplers and twins, which would otherwise keep them (and their device) alive.
void drop_twins() {
  for (TwinEntry& e : g_s->twins) e = TwinEntry{};
}

void show_label() {
  LARGE_INTEGER now{}, freq{};
  QueryPerformanceCounter(&now);
  QueryPerformanceFrequency(&freq);
  g_s->label_until = now.QuadPart + static_cast<LONGLONG>(g_label_seconds * static_cast<double>(freq.QuadPart));
}

void stand_down(const char* why) {
  log::write("%s; the game runs as without the mod", why);
  show_label();
  g_s->stood_down = true;
  g_s->upscaling = false;
  drop_twins();
  g_s->upscaler.reset();
  g_active.store(false);
}

bool count_failure(const char* step, const std::string& why) {
  std::vector<Failure>& logged = g_s->failures_logged;
  const bool seen = std::any_of(logged.begin(), logged.end(),
                                [&](const Failure& f) { return f.step == step && f.why == why; });
  if (!seen && logged.size() < kMaxLoggedFailures) {
    logged.push_back({step, why});
    log::write("%s failed: %s", step, why.c_str());
  }
  if (++g_s->failures >= kMaxFailures) {
    char reason[512];
    std::snprintf(reason, sizeof reason, "the upscaler failed %d frames in a row, the last at %s: %s", kMaxFailures,
                  step, why.c_str());
    stand_down(reason);
  }
  return false;
}

bool skip_frame(const char* why) {
  if (!g_s->frame_skip_logged) {
    g_s->frame_skip_logged = true;
    log::write("a frame drawn without the upscaler: %s", why);
  }
  return false;
}

UINT byte_width(ID3D11Buffer* b) {
  D3D11_BUFFER_DESC desc{};
  b->GetDesc(&desc);
  return desc.ByteWidth;
}

// The ViewProj of the buffer bound now, if its last write was seen. An unseen buffer is watched from now on.
const float* bound_viewproj(ID3D11Buffer* bound) {
  if (!bound) return nullptr;
  for (const Watch& w : g_s->globals)
    if (w.buffer.Get() == bound) return w.valid ? w.data : nullptr;
  if (byte_width(bound) < kViewProjOffset + kViewProjBytes) return nullptr;
  Watch& w = g_s->globals[g_s->globals_next];
  g_s->globals_next = (g_s->globals_next + 1) % kGlobalsWatches;
  w = Watch{};
  w.buffer = bound;
  return nullptr;
}

ComPtr<ID3D11Texture2D> texture_of(ID3D11View* view) {
  ComPtr<ID3D11Resource> res;
  view->GetResource(&res);
  ComPtr<ID3D11Texture2D> tex;
  if (res) res.As(&tex);
  return tex;
}

void poll_toggle() {
  const bool down = g_cfg.toggle_key != 0 && g_key_is_down(g_cfg.toggle_key);
  if (down && !g_s->key_down && g_our_window_in_front()) {
    const bool on = !g_enabled.load();
    g_enabled.store(on);
    if (on)
      g_s->force_reset = true;
    else
      drop_twins();
    log::write("toggle key: mod %s", on ? "on" : "off (the game's own FSR 1.0)");
    show_label();
  }
  g_s->key_down = down;
}

// Called at each TAA draw, before anything changes: the frame that just ended is filed under what drew it.
void note_frame(bool easu_followed) {
  LARGE_INTEGER now{}, freq{};
  QueryPerformanceCounter(&now);
  QueryPerformanceFrequency(&freq);
  const double ms_per_tick = 1000.0 / static_cast<double>(freq.QuadPart);
  if (!g_s->last_taa) {
    g_s->last_taa = g_s->timing_start = now.QuadPart;
    g_s->calls = {};
    return;
  }
  const FrameMode mode = !easu_followed ? FrameMode::Native : g_s->upscaling ? FrameMode::Mod : FrameMode::GameFsr;
  g_s->times.add_frame(mode, static_cast<double>(now.QuadPart - g_s->last_taa) * ms_per_tick);
  g_s->last_taa = now.QuadPart;
  const double seconds = static_cast<double>(now.QuadPart - g_s->timing_start) * ms_per_tick / 1000.0;
  if (seconds < g_timing_seconds) return;
  std::string name;
  if (g_s->upscaler) {
    const Upscaler::GpuTime gpu = g_s->upscaler->take_gpu_time();
    g_s->times.add_fsr_gpu(gpu.ms, gpu.frames);
    g_s->times.add_handover(gpu.span_ms, gpu.span_frames);
    g_s->times.add_mod_cpu_parts(g_s->upscaler->take_cpu_time());
    name = g_s->upscaler->version_name();
  }
  g_s->times.add_calls(g_s->calls);
  if (!g_s->times.empty()) log::write("%s", g_s->times.describe(seconds, name).c_str());
  g_s->times = FrameTimes{};
  g_s->calls = {};
  g_s->timing_start = now.QuadPart;
}

bool taa_draw(ID3D11DeviceContext* ctx) {
  sync_generation();
  note_frame(g_s->easu_since_taa);
  const bool had_taa = g_s->ever_taa_draw;
  g_s->ever_taa_draw = true;
  const bool easu_follows = g_s->easu_since_taa;
  g_s->easu_since_taa = false;
  g_s->taa_skipped = false;

  // The camera is in the vertex-shader Globals, still bound to VS cb0 from the pass before TAA; the pixel-shader
  // Globals at PS cb0 hold no ViewProj (checked in the captures with tools/recon/renderdoc/fov.py).
  ComPtr<ID3D11Buffer> cbs[2];
  ctx->VSGetConstantBuffers(0, 1, cbs[0].GetAddressOf());
  ctx->PSGetConstantBuffers(1, 1, cbs[1].GetAddressOf());
  const bool cb1_ok = g_s->cb1.valid && cbs[1] && g_s->cb1.buffer.Get() == cbs[1].Get();
  g_s->cb1.valid = false;
  const float* viewproj = bound_viewproj(cbs[0].Get());
  g_s->frame_viewproj_ok = viewproj != nullptr;
  if (cb1_ok) std::memcpy(g_s->frame_cb1, g_s->cb1.data, sizeof g_s->frame_cb1);
  if (viewproj) std::memcpy(g_s->frame_viewproj, viewproj, sizeof g_s->frame_viewproj);

  if (g_s->stood_down) return false;
  poll_toggle();
  if (!g_enabled.load()) {
    g_s->upscaling = false;
    return false;
  }
  // The frame keeps its TAA unless an EASU pass is there to be replaced: the first frame, or the game's FSR set to
  // off. The history starts over once upscaling resumes.
  if (!easu_follows) {
    g_s->upscaling = false;
    g_s->force_reset = true;
    if (had_taa && !g_s->fsr_off_logged) {
      g_s->fsr_off_logged = true;
      log::write("no FSR 1.0 pass after TAA: pick an FSR level in the game's menu for the mod to replace");
    }
    return false;
  }

  if (!g_s->upscaler) {
    ComPtr<ID3D11Device> device;
    ctx->GetDevice(&device);
    std::string why;
    g_s->upscaler = Upscaler::create(device.Get(), g_cfg, why);
    if (!g_s->upscaler) {
      stand_down(("the upscaler cannot run: " + why).c_str());
      return false;
    }
    g_s->force_reset = true;
  }
  if (!cb1_ok) return skip_frame("the TAA constants were not written while the TAA shader was bound");

  ComPtr<ID3D11ShaderResourceView> scene, velocity, depth;
  ctx->PSGetShaderResources(0, 1, scene.GetAddressOf());
  ctx->PSGetShaderResources(2, 1, velocity.GetAddressOf());
  ctx->PSGetShaderResources(3, 1, depth.GetAddressOf());
  ComPtr<ID3D11RenderTargetView> rtv;
  ctx->OMGetRenderTargets(1, rtv.GetAddressOf(), nullptr);
  if (!scene || !velocity || !depth || !rtv) return skip_frame("a TAA input or its render target is not bound");

  const ComPtr<ID3D11Texture2D> src = texture_of(scene.Get());
  const ComPtr<ID3D11Texture2D> dst = texture_of(rtv.Get());
  if (!src || !dst) return skip_frame("the TAA input or output is not a 2D texture");
  D3D11_TEXTURE2D_DESC sd{}, dd{};
  src->GetDesc(&sd);
  dst->GetDesc(&dd);
  if (sd.Width != dd.Width || sd.Height != dd.Height || sd.Format != dd.Format || sd.MipLevels != dd.MipLevels ||
      sd.ArraySize != dd.ArraySize || sd.SampleDesc.Count != dd.SampleDesc.Count)
    return skip_frame("the TAA input and output differ in size or format");

  std::string why;
  if (!g_s->upscaler->capture_scene(ctx, depth.Get(), velocity.Get(), dd.Width, dd.Height, why))
    return count_failure("capturing depth and motion", why);
  ctx->CopyResource(dst.Get(), src.Get());
  g_s->render_w = dd.Width;
  g_s->render_h = dd.Height;
  g_s->taa_skipped = true;
  return true;
}

bool easu_draw(ID3D11DeviceContext* ctx) {
  sync_generation();
  g_s->easu_since_taa = true;
  const bool taa_skipped = g_s->taa_skipped;
  g_s->taa_skipped = false;
  g_s->upscaling = false;
  if (!taa_skipped) {
    if (g_enabled.load() && !g_s->stood_down && !g_s->ever_taa_draw && !g_s->taa_off_logged) {
      g_s->taa_off_logged = true;
      log::write("TAA is not on: set anti-aliasing to TAA in the game's menu");
    }
    return false;
  }

  ComPtr<ID3D11ShaderResourceView> color;
  ctx->PSGetShaderResources(0, 1, color.GetAddressOf());
  ComPtr<ID3D11RenderTargetView> rtv;
  ctx->OMGetRenderTargets(1, rtv.GetAddressOf(), nullptr);
  if (!color || !rtv) return count_failure("upscaling", "EASU's input or render target is not bound");
  const ComPtr<ID3D11Texture2D> out = texture_of(rtv.Get());
  if (!out) return count_failure("upscaling", "EASU's render target is not a 2D texture");
  D3D11_TEXTURE2D_DESC od{};
  out->GetDesc(&od);

  const float* cb = g_s->frame_cb1;
  UpscaleParams p{};
  p.render_width = g_s->render_w;
  p.render_height = g_s->render_h;
  p.display_width = od.Width;
  p.display_height = od.Height;
  const math::Float2 jitter = math::fsr_jitter(cb[0], cb[1], g_cfg.flip_jitter_y);
  p.jitter_x = jitter.x;
  p.jitter_y = jitter.y;
  if (const auto range = math::depth_range(cb[2], cb[3])) {
    p.near_m = range->near_m;
    p.far_m = range->far_m;
  } else {
    p.near_m = 0.01f;
    p.far_m = 40000.0f;
    if (!g_s->depth_fallback_logged) {
      g_s->depth_fallback_logged = true;
      log::write("the TAA constants hold no depth range (%g, %g); using 0.01 to 40000 m", cb[2], cb[3]);
    }
  }
  const float aspect = static_cast<float>(p.render_width) / static_cast<float>(p.render_height);
  const auto fov = g_s->frame_viewproj_ok ? math::vertical_fov(g_s->frame_viewproj, aspect) : std::nullopt;
  p.fov_y_rad = fov ? *fov : 1.04719755f;  // 60 degrees
  if (!fov && !g_s->fov_fallback_logged) {
    g_s->fov_fallback_logged = true;
    log::write("no field of view in the game's constants; using 60 degrees");
  }

  LARGE_INTEGER now{}, freq{};
  QueryPerformanceCounter(&now);
  QueryPerformanceFrequency(&freq);
  const float ms = g_s->last_upscale ? static_cast<float>(static_cast<double>(now.QuadPart - g_s->last_upscale) *
                                                         1000.0 / static_cast<double>(freq.QuadPart))
                                    : 1000.0f / 60.0f;
  p.frame_ms = std::clamp(ms, 1.0f, 100.0f);
  p.reset = cb[4] != 0.0f || g_s->force_reset || p.render_width != g_s->last_render_w ||
            p.render_height != g_s->last_render_h || p.display_width != g_s->last_display_w ||
            p.display_height != g_s->last_display_h;

  std::string why;
  if (!g_s->upscaler->upscale(ctx, color.Get(), rtv.Get(), p, why)) return count_failure("upscaling", why);
  g_s->upscaling = true;
  g_s->last_upscale = now.QuadPart;
  g_s->last_render_w = p.render_width;
  g_s->last_render_h = p.render_height;
  g_s->last_display_w = p.display_width;
  g_s->last_display_h = p.display_height;
  g_s->force_reset = false;
  g_s->failures = 0;
  if (!g_s->version_logged) {
    g_s->version_logged = true;
    show_label();
    log::write("%s upscales %ux%u to %ux%u", g_s->upscaler->version_name().c_str(), p.render_width, p.render_height,
               p.display_width, p.display_height);
  }
  return true;
}

// Names what drew this frame's EASU pass: the mod (`upscaled`, so the upscaler exists and has its name) or the game.
std::string label_text(bool upscaled) {
  if (g_s->stood_down) return "FSR 1.0 (game) - mod stopped, see cotw-fsr.log";
  if (!upscaled) return "FSR 1.0 (game)";
  return g_s->upscaler->version_name();
}

// After the EASU pass, whether the mod or the game drew it, while the label is due. A failure only turns the label off.
void draw_label(ID3D11DeviceContext* ctx, bool upscaled) {
  if (!g_s->label_until || g_s->label_failed) return;
  LARGE_INTEGER now{};
  QueryPerformanceCounter(&now);
  if (now.QuadPart >= g_s->label_until) {
    g_s->label_until = 0;
    return;
  }
  ComPtr<ID3D11RenderTargetView> rtv;
  ctx->OMGetRenderTargets(1, rtv.GetAddressOf(), nullptr);
  const ComPtr<ID3D11Texture2D> target = rtv ? texture_of(rtv.Get()) : nullptr;
  const std::string text = label_text(upscaled);
  std::string why = "the FSR 1.0 pass has no 2D render target";
  bool ok = false;
  try {
    if (target) ok = g_s->label.draw(ctx, target.Get(), text, why);
  } catch (const std::exception& e) {
    why = e.what();
  }
  if (ok) g_s->label_shown = text;
  if (!ok) {
    g_s->label_failed = true;
    log::write("the on-screen FSR label is off: %s", why.c_str());
  }
}

template <typename F>
bool guarded(F&& step, ID3D11DeviceContext* ctx) {
  try {
    return step(ctx);
  } catch (const std::exception& e) {
    return count_failure("a frame", e.what());
  } catch (...) {
    return count_failure("a frame", "unknown error");
  }
}

void check_shaders_found() {
  g_s->shader_check_done = true;
  const bool taa = g_seen_taa_ps.load(), easu = g_seen_easu_ps.load();
  if (taa && easu) return;
  log::write("the game has not created its %s shader after %llu draws: a game update may have changed the shaders "
             "the mod looks for, so it does nothing",
             !taa && !easu ? "TAA and EASU" : (!taa ? "TAA" : "EASU"),
             static_cast<unsigned long long>(kShaderCheckDraws));
}

// ---- Hooks ----

HRESULT STDMETHODCALLTYPE create_pixel_shader(ID3D11Device* d, const void* code, SIZE_T size,
                                              ID3D11ClassLinkage* linkage, ID3D11PixelShader** out) {
  const HRESULT hr = device_table(d).create_ps(d, code, size, linkage, out);
  if (SUCCEEDED(hr) && out && *out) {
    try {
      remember_shader(*out, code, size);
    } catch (...) {
      log::write("could not record a created pixel shader");
    }
  }
  return hr;
}

// The game gets the sampler it asked for. A scene sampler (negative bias) also gets a twin with the mod's extra bias,
// which PSSetSamplers binds in its place only while the mod upscales, so the toggle and a stand-down give the
// game's own bias back.
void attach_sharper_twin(ID3D11Device* d, CreateSamplerStateFn original, const D3D11_SAMPLER_DESC& desc,
                         ID3D11SamplerState* sampler) {
  UINT size = sizeof(IUnknown*);
  IUnknown* existing = nullptr;
  if (SUCCEEDED(sampler->GetPrivateData(testing::kSharperSampler, &size, &existing)) && existing) {
    existing->Release();  // the runtime returned a sampler made earlier from the same description
    return;
  }
  D3D11_SAMPLER_DESC adjusted = desc;
  adjusted.MipLODBias = math::adjust_mip_bias(desc.MipLODBias, g_cfg.mip_bias_offset);
  ComPtr<ID3D11SamplerState> twin;
  if (FAILED(original(d, &adjusted, &twin)) || twin.Get() == sampler) return;
  if (FAILED(sampler->SetPrivateDataInterface(testing::kSharperSampler, twin.Get()))) return;
  if (!g_bias_logged.exchange(true))
    log::write("texture mip bias %.2f -> %.2f while the mod upscales", desc.MipLODBias, adjusted.MipLODBias);
}

HRESULT STDMETHODCALLTYPE create_sampler_state(ID3D11Device* d, const D3D11_SAMPLER_DESC* desc,
                                               ID3D11SamplerState** out) {
  const CreateSamplerStateFn original = device_table(d).create_sampler;
  const HRESULT hr = original(d, desc, out);
  if (SUCCEEDED(hr) && desc && out && *out && desc->MipLODBias < 0.0f && g_cfg.mip_bias_offset != 0.0f &&
      g_active.load())
    attach_sharper_twin(d, original, *desc, *out);
  if (SUCCEEDED(hr)) g_sampler_epoch.fetch_add(1, std::memory_order_release);
  return hr;
}

// What PSSetSamplers binds for the game's `sampler` while the mod upscales: its twin, or the sampler itself. Only a
// miss asks the sampler's private data. An evicted twin stays alive through its sampler's private data, so a twin
// already picked in the same call is still there when it is bound.
ID3D11SamplerState* sharper(ID3D11SamplerState* sampler) {
  const auto key = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(sampler));
  TwinEntry& e = g_s->twins[key * 0x9E3779B97F4A7C15ull >> (64 - kTwinBits)];
  if (e.sampler.Get() != sampler) {
    IUnknown* twin = nullptr;
    UINT size = sizeof twin;
    if (FAILED(sampler->GetPrivateData(testing::kSharperSampler, &size, &twin))) twin = nullptr;
    e.twin.Attach(static_cast<ID3D11SamplerState*>(twin));  // stored from an ID3D11SamplerState*, with a reference
    e.sampler = sampler;
  }
  return e.twin ? e.twin.Get() : sampler;
}

void STDMETHODCALLTYPE ps_set_samplers(ID3D11DeviceContext* c, UINT start, UINT count,
                                       ID3D11SamplerState* const* samplers) {
  const PSSetSamplersFn original = context_table(c).ps_set_samplers;
  if (c != g_immediate.load(std::memory_order_relaxed)) return original(c, start, count, samplers);
  ++g_s->calls.samplers;
  if (!g_s->upscaling || !samplers || count > D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT)
    return original(c, start, count, samplers);
  const unsigned epoch = g_sampler_epoch.load(std::memory_order_acquire);
  if (epoch != g_s->twin_epoch) {
    drop_twins();
    g_s->twin_epoch = epoch;
  }
  ID3D11SamplerState* bound[D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT];
  for (UINT i = 0; i < count; ++i) bound[i] = samplers[i] ? sharper(samplers[i]) : nullptr;
  original(c, start, count, bound);
}

void follow(ID3D11DeviceContext* c) {
  std::lock_guard guard(g_install_lock);
  if (g_immediate.load() == c) return;
  g_immediate.store(c, std::memory_order_release);
  g_generation.fetch_add(1, std::memory_order_release);
  log::write("following the device that draws the game's TAA and FSR 1.0 passes");
}

void STDMETHODCALLTYPE draw(ID3D11DeviceContext* c, UINT vertices, UINT first) {
  if (c == g_immediate.load(std::memory_order_relaxed)) {
    ++g_s->calls.draws;
    if (!g_s->shader_check_done && ++g_s->draws >= kShaderCheckDraws) check_shaders_found();
    LARGE_INTEGER t0{}, t1{};
    if (g_s->bound == Kind::Taa) {
      QueryPerformanceCounter(&t0);
      if (guarded(taa_draw, c)) {
        QueryPerformanceCounter(&t1);
        g_s->taa_cpu = t1.QuadPart - t0.QuadPart;
        return;
      }
    }
    if (g_s->bound == Kind::Easu) {
      g_s->label_shown.clear();
      QueryPerformanceCounter(&t0);
      const bool upscaled = guarded(easu_draw, c);
      if (upscaled) {
        QueryPerformanceCounter(&t1);
        LARGE_INTEGER freq{};
        QueryPerformanceFrequency(&freq);
        // The upscale that made FSR's context is left out, as the upscaler leaves it out of the parts.
        if (!g_s->upscaler->made_context())
          g_s->times.add_mod_cpu(static_cast<double>(t1.QuadPart - t0.QuadPart + g_s->taa_cpu) * 1000.0 /
                                static_cast<double>(freq.QuadPart));
      } else {
        context_table(c).draw(c, vertices, first);
      }
      g_s->taa_cpu = 0;
      draw_label(c, upscaled);
      return;
    }
  }
  context_table(c).draw(c, vertices, first);
}

// A hardware context's function table lives in the context object, and the runtime rewrites its draw slots when the
// context changes internal mode (seen on an RX 7800 XT after a Map for reading and after the upscale), which drops
// the Draw hook; the slots for PSSetShader, PSSetSamplers, Map and Unmap stay. Each rewrite leaves the runtime's Draw
// for the new mode in the slot, so that becomes the original to call, and the hook goes back in. Called from the
// hooks that stay, on the followed (render-thread) context only.
void keep_draw_hooked(ID3D11DeviceContext* c) {
  void** vtbl = *reinterpret_cast<void***>(c);
  void* const current = vtbl[kDraw];
  if (current == reinterpret_cast<void*>(&draw)) return;
  const int n = g_context_table_count.load(std::memory_order_acquire);
  for (int i = 0; i < n; ++i) {
    if (g_context_tables[i].vtbl != vtbl) continue;
    g_context_tables[i].draw = reinterpret_cast<DrawFn>(current);
    if (!patch(vtbl, kDraw, &draw)) log::write("cannot hook Draw again (error %lu)", GetLastError());
    return;
  }
}

void STDMETHODCALLTYPE ps_set_shader(ID3D11DeviceContext* c, ID3D11PixelShader* ps,
                                     ID3D11ClassInstance* const* instances, UINT count) {
  if (c == g_immediate.load(std::memory_order_relaxed)) {
    ++g_s->calls.shaders;
    g_s->bound = kind_of(ps);
    keep_draw_hooked(c);
  } else if (const Kind kind = kind_of(ps); kind != Kind::None && c->GetType() == D3D11_DEVICE_CONTEXT_IMMEDIATE) {
    follow(c);
    g_s->bound = kind;
    keep_draw_hooked(c);
  }
  context_table(c).ps_set_shader(c, ps, instances, count);
}

HRESULT STDMETHODCALLTYPE map(ID3D11DeviceContext* c, ID3D11Resource* res, UINT sub, D3D11_MAP type, UINT flags,
                              D3D11_MAPPED_SUBRESOURCE* mapped) {
  const HRESULT hr = context_table(c).map(c, res, sub, type, flags, mapped);
  if (c != g_immediate.load(std::memory_order_relaxed)) return hr;
  ++g_s->calls.maps;
  const bool writes = type == D3D11_MAP_WRITE_DISCARD || type == D3D11_MAP_WRITE;
  if (res && SUCCEEDED(hr) && writes && mapped) {
    if (g_s->bound == Kind::Taa) {
      D3D11_RESOURCE_DIMENSION dim{};
      res->GetType(&dim);
      if (dim == D3D11_RESOURCE_DIMENSION_BUFFER) {
        auto* buffer = static_cast<ID3D11Buffer*>(res);
        if (byte_width(buffer) >= kCb1Bytes) {
          if (g_s->cb1.buffer.Get() != buffer) g_s->cb1.buffer = buffer;
          g_s->cb1.mapped = mapped->pData;
          g_s->cb1.valid = false;
        }
      }
    }
    for (Watch& w : g_s->globals)
      if (res == w.buffer.Get()) w.mapped = mapped->pData;
  }
  return hr;
}

void STDMETHODCALLTYPE unmap(ID3D11DeviceContext* c, ID3D11Resource* res, UINT sub) {
  if (c == g_immediate.load(std::memory_order_relaxed) && res) {
    // Mapped constant memory is uncached, so only these copies read it back.
    if (res == g_s->cb1.buffer.Get() && g_s->cb1.mapped) {
      if (g_s->bound == Kind::Taa) {
        std::memcpy(g_s->cb1.data, g_s->cb1.mapped, kCb1Bytes);
        g_s->cb1.valid = true;
      }
      g_s->cb1.mapped = nullptr;
    }
    for (Watch& w : g_s->globals) {
      if (res != w.buffer.Get() || !w.mapped) continue;
      std::memcpy(w.data, static_cast<const std::uint8_t*>(w.mapped) + kViewProjOffset, kViewProjBytes);
      w.valid = true;
      w.mapped = nullptr;
    }
  }
  context_table(c).unmap(c, res, sub);
  if (c == g_immediate.load(std::memory_order_relaxed)) keep_draw_hooked(c);
}

// The entry for `vtbl`, to be (re)filled. A known table whose slot no longer holds the hook belongs to a new object at
// a gone one's address (a context's table lives in the context object), so its entry is reused. Null when the table
// is hooked already or there is no room.
template <typename T>
T* entry_to_fill(T (&tables)[kMaxTables], std::atomic<int>& count, void** vtbl, int slot, void* hook,
                 const char* what) {
  if (const T* found = find_table(tables, count, vtbl)) {
    if (vtbl[slot] == hook) return nullptr;
    return &tables[found - tables];
  }
  const int n = count.load();
  if (n == kMaxTables) {
    log::write("too many %s function tables; this one is not hooked", what);
    return nullptr;
  }
  tables[n].vtbl = vtbl;
  count.store(n + 1, std::memory_order_release);
  return &tables[n];
}

void patch_device(ID3D11Device* device) {
  void** vtbl = *reinterpret_cast<void***>(device);
  DeviceTable* t = entry_to_fill(g_device_tables, g_device_table_count, vtbl, kCreatePixelShader,
                                 reinterpret_cast<void*>(&create_pixel_shader), "device");
  if (!t) return;
  *t = {vtbl, reinterpret_cast<CreatePixelShaderFn>(vtbl[kCreatePixelShader]),
        reinterpret_cast<CreateSamplerStateFn>(vtbl[kCreateSamplerState])};
  if (!patch(vtbl, kCreatePixelShader, &create_pixel_shader) || !patch(vtbl, kCreateSamplerState, &create_sampler_state))
    log::write("cannot patch the device's function table (error %lu)", GetLastError());
}

void patch_context(ID3D11DeviceContext* context) {
  void** vtbl = *reinterpret_cast<void***>(context);
  ContextTable* t = entry_to_fill(g_context_tables, g_context_table_count, vtbl, kMap,
                                  reinterpret_cast<void*>(&map), "device context");
  if (!t) return;
  *t = {vtbl, reinterpret_cast<PSSetSamplersFn>(vtbl[kPSSetSamplers]),
        reinterpret_cast<PSSetShaderFn>(vtbl[kPSSetShader]), reinterpret_cast<DrawFn>(vtbl[kDraw]),
        reinterpret_cast<MapFn>(vtbl[kMap]), reinterpret_cast<UnmapFn>(vtbl[kUnmap])};
  if (!patch(vtbl, kPSSetSamplers, &ps_set_samplers) || !patch(vtbl, kPSSetShader, &ps_set_shader) ||
      !patch(vtbl, kDraw, &draw) || !patch(vtbl, kMap, &map) || !patch(vtbl, kUnmap, &unmap))
    log::write("cannot patch the device context's function table (error %lu)", GetLastError());
}

}  // namespace

void install(ID3D11Device* device, ID3D11DeviceContext* context) {
  if (!device || !context) return;
  try {
    std::lock_guard guard(g_install_lock);
    static bool config_loaded = false;
    if (!config_loaded) {
      config_loaded = true;
      std::vector<std::string> problems;
      g_cfg = load_config(problems);
      for (const std::string& p : problems) log::write("cotw-fsr.ini: %s", p.c_str());
      log::write("COTW FSR " COTW_FSR_VERSION
                 ", settings: upscaler %s, toggle key 0x%x, flip_jitter_y %s, mip_bias_offset %.2f",
                 g_cfg.upscaler == UpscalerChoice::Fsr3 ? "fsr3" : "auto", g_cfg.toggle_key,
                 g_cfg.flip_jitter_y ? "true" : "false", g_cfg.mip_bias_offset);
    }
    if (context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE) {
      log::write("the device's context is not an immediate context; not hooked");
      return;
    }
    patch_device(device);
    patch_context(context);
    if (!g_immediate.load()) {
      g_immediate.store(context, std::memory_order_release);
      g_generation.fetch_add(1, std::memory_order_release);
    } else if (context != g_immediate.load()) {
      log::write("another device was created (by the game or an overlay); the mod moves to it only if it draws "
                 "the game's TAA");
    }
  } catch (const std::exception& e) {
    log::write("hooking the device failed: %s", e.what());
  }
}

namespace testing {

void register_shader(ID3D11PixelShader* ps, bool taa) { remember_kind(ps, taa ? Kind::Taa : Kind::Easu); }

void set_label_seconds(double seconds) { g_label_seconds = seconds; }

void hide_label_now() {
  if (g_s->label_until) g_s->label_until = 1;
}

const std::string& shown_label() { return g_s->label_shown; }

void set_timing_seconds(double seconds) { g_timing_seconds = seconds; }

void set_toggle_input(bool (*key_down)(int vk), bool (*in_front)()) {
  g_key_is_down = key_down ? key_down : key_is_down;
  g_our_window_in_front = in_front ? in_front : our_window_in_front;
}

}  // namespace testing

}  // namespace cotw::hooks
