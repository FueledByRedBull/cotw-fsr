#pragma once

// Frame times gathered between two timing lines in the log, split by what drew the frame, so pressing the toggle key
// shows what the mod costs. No D3D here, so tests can run it.
#include <string>

namespace cotw {

enum class FrameMode { Mod, GameFsr, Native };

class FrameTimes {
 public:
  static constexpr double kLongestFrameMs = 250.0;  // longer gaps are loading screens or a minimized game

  void add_frame(FrameMode mode, double ms);
  void add_fsr_gpu(double ms_sum, unsigned frames);  // the upscaler's GPU time, summed over `frames` upscales
  void add_handover(double ms_sum, unsigned frames);  // the same with the hand-over, on the game's GPU timeline
  void add_mod_cpu(double ms);                        // the mod's own CPU time in one upscaled frame
  bool empty() const;

  // One log line, for example "last 10 s: FSR 4.1.2 16.4 ms a frame (61 fps, 610 frames), FSR itself 2.9 ms on the
  // GPU (3.2 ms with the hand-over), mod CPU 0.3 ms; the game's FSR 1.0 14.1 ms a frame (71 fps, 120 frames)".
  // `upscaler` names the mod's upscaler.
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
};

}  // namespace cotw
