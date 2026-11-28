#pragma once

// Frame times gathered between two timing lines in the log, split by what drew the frame, so pressing the toggle key
// shows what the mod costs. No D3D here, so tests can run it.
#include <string>

namespace cotw {

enum class FrameMode { Mod, GameFsr, Native };

// Calls the hooks saw on the game's immediate context.
struct CallCounts {
  unsigned draws = 0, shaders = 0, samplers = 0, maps = 0;
};

// Where the upscaler's part of the mod's CPU time went, summed over `frames` upscales: recording FSR's commands, the
// flush of the game's device, the submit to the D3D12 queue, and waiting for the GPU to finish an earlier frame.
struct CpuParts {
  double commands_ms = 0.0, flush_ms = 0.0, submit_ms = 0.0, wait_ms = 0.0;
  unsigned frames = 0;
};

class FrameTimes {
 public:
  static constexpr double kLongestFrameMs = 250.0;  // longer gaps are loading screens or a minimized game

  // Every frame counts towards the hooked calls a frame; only those of up to kLongestFrameMs towards the frame times.
  void add_frame(FrameMode mode, double ms);
  void add_fsr_gpu(double ms_sum, unsigned frames);  // the upscaler's GPU time, summed over `frames` upscales
  void add_handover(double ms_sum, unsigned frames);  // the same with the hand-over, on the game's GPU timeline
  void add_mod_cpu(double ms);                        // the mod's own CPU time in one upscaled frame, waits included
  void add_mod_cpu_parts(const CpuParts& parts);      // where the upscaler's part of that time went
  void add_calls(const CallCounts& calls);  // hooked calls made while the frames above were drawn
  bool empty() const;

  // One log line, for example "last 10 s: FSR 4.1.2 16.4 ms a frame (61 fps, 610 frames), FSR itself 2.9 ms on the
  // GPU (3.2 ms with the hand-over), mod CPU 0.31 ms (FSR commands 0.12, flush 0.11, submit 0.04, waiting for the GPU
  // 0.00); the game's FSR 1.0 14.1 ms a frame (71 fps, 120 frames); 41230 hooked calls a frame (draw 12400, shader
  // 9800, sampler 7030, map 12000)". `upscaler` names the mod's upscaler.
  std::string describe(double seconds, const std::string& upscaler) const;

 private:
  double ms_[3] = {};
  unsigned frames_[3] = {};
  double gpu_ms_ = 0.0;
  unsigned gpu_frames_ = 0;
  double handover_ms_ = 0.0;
  unsigned handover_frames_ = 0;
  double cpu_ms_ = 0.0;
  unsigned cpu_frames_ = 0;
  CpuParts parts_;
  CallCounts calls_;
  unsigned call_frames_ = 0;
};

}  // namespace cotw
