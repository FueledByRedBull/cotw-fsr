#include "timing.h"

#include <cstdio>

namespace cotw {

void FrameTimes::add_frame(FrameMode mode, double ms) {
  if (!(ms > 0.0) || ms > kLongestFrameMs) return;
  const int i = static_cast<int>(mode);
  ms_[i] += ms;
  ++frames_[i];
}

void FrameTimes::add_fsr_gpu(double ms_sum, unsigned frames) {
  if (frames == 0 || !(ms_sum >= 0.0)) return;
  gpu_ms_ += ms_sum;
  gpu_frames_ += frames;
}

void FrameTimes::add_handover(double ms_sum, unsigned frames) {
  if (frames == 0 || !(ms_sum >= 0.0)) return;
  handover_ms_ += ms_sum;
  handover_frames_ += frames;
}

void FrameTimes::add_mod_cpu(double ms) {
  if (!(ms >= 0.0) || ms > kLongestFrameMs) return;
  cpu_ms_ += ms;
  ++cpu_frames_;
}

bool FrameTimes::empty() const { return frames_[0] + frames_[1] + frames_[2] == 0; }

std::string FrameTimes::describe(double seconds, const std::string& upscaler) const {
  char buf[160];
  std::snprintf(buf, sizeof buf, "last %.0f s:", seconds);
  std::string line = buf;
  const std::string names[3] = {upscaler.empty() ? "the mod" : upscaler, "the game's FSR 1.0", "no FSR (native)"};
  bool first = true;
  for (int i = 0; i < 3; ++i) {
    if (frames_[i] == 0) continue;
    const double avg = ms_[i] / frames_[i];
    std::snprintf(buf, sizeof buf, " %.1f ms a frame (%.0f fps, %u frames)", avg, 1000.0 / avg, frames_[i]);
    line += (first ? " " : "; ") + names[i] + buf;
    first = false;
    if (i != 0) continue;
    if (gpu_frames_ > 0) {
      std::snprintf(buf, sizeof buf, ", FSR itself %.1f ms on the GPU", gpu_ms_ / gpu_frames_);
      line += buf;
    }
    if (handover_frames_ > 0) {
      std::snprintf(buf, sizeof buf, " (%.1f ms with the hand-over)", handover_ms_ / handover_frames_);
      line += buf;
    }
    if (cpu_frames_ > 0) {
      std::snprintf(buf, sizeof buf, ", mod CPU %.1f ms", cpu_ms_ / cpu_frames_);
      line += buf;
    }
  }
  return line;
}

}  // namespace cotw
