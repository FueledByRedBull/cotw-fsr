#include <cstdio>
#include <string>

#include "timing.h"

using cotw::FrameMode;
using cotw::FrameTimes;

static int g_failures = 0;

static void check(bool ok, const char* what) {
  if (!ok) {
    std::fprintf(stderr, "FAIL: %s\n", what);
    ++g_failures;
  }
}

static bool has(const std::string& s, const char* part) { return s.find(part) != std::string::npos; }

int main() {
  FrameTimes empty;
  check(empty.empty(), "nothing added is empty");

  FrameTimes gaps;
  gaps.add_frame(FrameMode::Mod, 0.0);
  gaps.add_frame(FrameMode::Mod, -3.0);
  gaps.add_frame(FrameMode::Mod, 251.0);
  check(gaps.empty(), "zero, negative and over-250 ms frames are left out");

  FrameTimes t;
  for (int i = 0; i < 4; ++i) t.add_frame(FrameMode::Mod, 20.0);
  t.add_frame(FrameMode::Native, 10.0);
  t.add_fsr_gpu(6.0, 2);
  t.add_fsr_gpu(5.0, 0);  // no frames: ignored
  t.add_handover(7.0, 2);
  t.add_mod_cpu(0.25);
  t.add_mod_cpu(0.35);
  t.add_mod_cpu(-1.0);  // ignored
  check(!t.empty(), "frames added");
  const std::string line = t.describe(10.0, "FSR 4.1.2");
  std::printf("%s\n", line.c_str());
  check(has(line, "last 10 s: FSR 4.1.2 20.0 ms a frame (50 fps, 4 frames), FSR itself 3.0 ms on the GPU (3.5 ms "
                  "with the hand-over), mod CPU 0.3 ms"),
        "the mod's frames, fps, GPU time, hand-over and CPU time");
  check(has(line, "; no FSR (native) 10.0 ms a frame (100 fps, 1 frames)"), "native frames follow");
  check(!has(line, "FSR 1.0"), "a mode with no frames is left out");

  FrameTimes game;
  game.add_frame(FrameMode::GameFsr, 12.5);
  game.add_fsr_gpu(3.0, 1);
  game.add_handover(4.0, 1);
  game.add_mod_cpu(0.5);
  const std::string g = game.describe(10.0, "");
  check(has(g, "last 10 s: the game's FSR 1.0 12.5 ms a frame (80 fps, 1 frames)"), "the game's FSR 1.0 alone");
  check(!has(g, "GPU") && !has(g, "hand-over") && !has(g, "CPU"), "the mod's costs only show next to its frames");

  if (g_failures) return 1;
  std::puts("timing_test: ok");
  return 0;
}
