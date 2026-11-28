#pragma once

// AMD FSR on the mod's own D3D12 device, fed from and writing back to the game's D3D11 device.
#include <d3d11.h>

#include <memory>
#include <string>

#include "config.h"
#include "timing.h"

namespace cotw {

struct UpscaleParams {
  unsigned render_width;
  unsigned render_height;
  unsigned display_width;
  unsigned display_height;
  float jitter_x;   // pixels, as FSR wants it (math::fsr_jitter)
  float jitter_y;
  float near_m;     // math::depth_range
  float far_m;
  float fov_y_rad;  // vertical field of view
  float frame_ms;   // time since the previous upscale
  bool reset;       // history is invalid: the game's TAA reset flag, the mod just turned on, or a size change
};

class Upscaler {
 public:
  // Makes a D3D12 device on the same graphics card as `game`, loads AMD's loader from the mod's folder and picks the
  // upscaler version (`cfg.upscaler`). Returns nothing, with `why` set to one log line, when FSR cannot run here.
  static std::unique_ptr<Upscaler> create(ID3D11Device* game, const Config& cfg, std::string& why);
  ~Upscaler();
  Upscaler(const Upscaler&) = delete;
  Upscaler& operator=(const Upscaler&) = delete;

  // At the TAA draw, on the game's immediate context: copies the depth (the game's reversed-Z D32S8 depth, as bound
  // to TAA t3) and the motion vectors (R16G16_FLOAT, UV, current minus previous, TAA t2) into textures shared with
  // the D3D12 device. Both are render size. Leaves the context's pipeline state as it found it.
  bool capture_scene(ID3D11DeviceContext* ctx, ID3D11ShaderResourceView* depth, ID3D11ShaderResourceView* velocity,
                     unsigned render_width, unsigned render_height, std::string& why);

  // At the EASU draw: copies the tonemapped colour (EASU t0, R8G8B8A8, render size), runs FSR on D3D12 with what
  // capture_scene took this frame, and copies the result into the texture behind `output` (EASU's render target,
  // display size). GPU waits only: the CPU never blocks on the GPU except to reuse a command allocator.
  bool upscale(ID3D11DeviceContext* ctx, ID3D11ShaderResourceView* color, ID3D11RenderTargetView* output,
               const UpscaleParams& p, std::string& why);

  // The version AMD's loader picked: "FSR " and AMD's version number. Empty until the first upscale made the FSR
  // context.
  const std::string& version_name() const;

  // FSR's GPU time, from timestamps around its work on the D3D12 queue, summed over the upscales that finished since
  // the last call; and the span on the game's GPU timeline from the colour copy to the copy back, which adds the
  // hand-over between the two devices. Zero frames where the card gives no timestamps.
  struct GpuTime {
    double ms;
    unsigned frames;
    double span_ms;
    unsigned span_frames;
  };
  GpuTime take_gpu_time();

  // The CPU time `upscale` took, summed over the upscales since the last call: recording FSR's commands, waiting for
  // the GPU to free a command allocator, the flush of the game's device, and the hand-over to the D3D12 queue (waits,
  // submit, signal). Only upscales that succeeded and did not make a new FSR context.
  CpuParts take_cpu_time();

  // Whether the last call to `upscale` made the FSR context. That upscale is left out of take_cpu_time.
  bool made_context() const;

  struct Impl;

 private:
  explicit Upscaler(std::unique_ptr<Impl> impl);
  std::unique_ptr<Impl> impl_;
};

}  // namespace cotw
