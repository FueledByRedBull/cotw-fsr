#include "timing.h"

#include <cstdio>

namespace cotw {

void FrameTimes::add_frame(FrameMode mode, double ms) {
  ++call_frames_;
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

// No upper limit, unlike add_frame: the parts have none, and both must cover the same upscales.
void FrameTimes::add_mod_cpu(double ms) {
  if (!(ms >= 0.0)) return;
  cpu_ms_ += ms;
  ++cpu_frames_;
}

void FrameTimes::add_mod_cpu_parts(const CpuParts& parts) {
  if (parts.frames == 0 || !(parts.commands_ms >= 0.0) || !(parts.flush_ms >= 0.0) || !(parts.submit_ms >= 0.0) ||
      !(parts.wait_ms >= 0.0))
    return;
  parts_.commands_ms += parts.commands_ms;
  parts_.flush_ms += parts.flush_ms;
  parts_.submit_ms += parts.submit_ms;
  parts_.wait_ms += parts.wait_ms;
  parts_.frames += parts.frames;
}

void FrameTimes::add_calls(const CallCounts& calls) {
  calls_.draws += calls.draws;
  calls_.shaders += calls.shaders;
  calls_.samplers += calls.samplers;
  calls_.maps += calls.maps;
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
      std::snprintf(buf, sizeof buf, ", mod CPU %.2f ms", cpu_ms_ / cpu_frames_);
      line += buf;
      if (parts_.frames > 0) {
        const double n = parts_.frames;
        std::snprintf(buf, sizeof buf, " (FSR commands %.2f, flush %.2f, submit %.2f, waiting for the GPU %.2f)",
                      parts_.commands_ms / n, parts_.flush_ms / n, parts_.submit_ms / n, parts_.wait_ms / n);
        line += buf;
      }
    }
  }
  const unsigned all_calls = calls_.draws + calls_.shaders + calls_.samplers + calls_.maps;
  if (call_frames_ > 0 && all_calls > 0) {
    const double n = call_frames_;
    std::snprintf(buf, sizeof buf, "; %.0f hooked calls a frame (draw %.0f, shader %.0f, sampler %.0f, map %.0f)",
                  all_calls / n, calls_.draws / n, calls_.shaders / n, calls_.samplers / n, calls_.maps / n);
    line += buf;
  }
  return line;
}

}  // namespace cotw
