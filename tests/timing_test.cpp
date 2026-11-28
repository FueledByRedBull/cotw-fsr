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
  // The parts, wait included, add up to less than the total.
  t.add_mod_cpu_parts({.commands_ms = 0.24, .flush_ms = 0.20, .submit_ms = 0.08, .wait_ms = 0.06, .frames = 2});
  // No frames, or a negative part: ignored.
  t.add_mod_cpu_parts({.commands_ms = 1.0, .flush_ms = 1.0, .submit_ms = 1.0, .wait_ms = 1.0});
  t.add_mod_cpu_parts({.commands_ms = -1.0, .flush_ms = 0.1, .submit_ms = 0.1, .wait_ms = 0.1, .frames = 1});
  t.add_mod_cpu_parts({.commands_ms = 0.1, .flush_ms = 0.1, .submit_ms = 0.1, .wait_ms = -1.0, .frames = 1});
  t.add_calls({62000, 49000, 35150, 60000});  // over the 5 frames above
  check(!t.empty(), "frames added");
  const std::string line = t.describe(10.0, "FSR 4.1.2");
  std::printf("%s\n", line.c_str());
  check(has(line, "last 10 s: FSR 4.1.2 20.0 ms a frame (50 fps, 4 frames), FSR itself 3.0 ms on the GPU (3.5 ms "
                  "with the hand-over), mod CPU 0.30 ms (FSR commands 0.12, flush 0.10, submit 0.04, waiting for "
                  "the GPU 0.03)"),
        "the mod's frames, fps, GPU time, hand-over, CPU time and its parts");
  check(has(line, "; no FSR (native) 10.0 ms a frame (100 fps, 1 frames)"), "native frames follow");
  check(!has(line, "FSR 1.0"), "a mode with no frames is left out");
  check(has(line, "; 41230 hooked calls a frame (draw 12400, shader 9800, sampler 7030, map 12000)"),
        "the hooked calls a frame, over the frames of every mode");

  // A loading screen: the long frame is left out of the frame times, but the calls made in it are counted, so the
  // calls a frame are over all three frames.
  FrameTimes loading;
  loading.add_frame(FrameMode::Mod, 20.0);
  loading.add_frame(FrameMode::Mod, 4000.0);
  loading.add_frame(FrameMode::Mod, 20.0);
  loading.add_calls({300, 600, 900, 1200});
  const std::string l = loading.describe(10.0, "FSR 4.1.2");
  check(has(l, "FSR 4.1.2 20.0 ms a frame (50 fps, 2 frames)"), "a frame over 250 ms is left out of the frame times");
  check(has(l, "; 1000 hooked calls a frame (draw 100, shader 200, sampler 300, map 400)"),
        "the hooked calls a frame are over every frame, the long one too");

  FrameTimes cpu_long;
  cpu_long.add_frame(FrameMode::Mod, 20.0);
  cpu_long.add_mod_cpu(300.0);
  cpu_long.add_mod_cpu_parts({.commands_ms = 0.1, .flush_ms = 0.1, .submit_ms = 0.1, .wait_ms = 299.0, .frames = 1});
  check(has(cpu_long.describe(10.0, "FSR 4.1.2"),
            ", mod CPU 300.00 ms (FSR commands 0.10, flush 0.10, submit 0.10, waiting for the GPU 299.00)"),
        "a long mod CPU time counts in the total as it does in the parts");

  FrameTimes whole;
  whole.add_frame(FrameMode::Mod, 20.0);
  whole.add_mod_cpu(0.5);
  const std::string w = whole.describe(10.0, "FSR 4.1.2");
  check(has(w, ", mod CPU 0.50 ms") && !has(w, "FSR commands"), "the CPU parts only show when they have frames");
  check(!has(w, "hooked calls"), "no hooked-call text without counted calls");

  FrameTimes idle;
  idle.add_frame(FrameMode::Mod, 20.0);
  idle.add_mod_cpu(0.35);
  idle.add_mod_cpu_parts({.commands_ms = 0.2, .flush_ms = 0.1, .submit_ms = 0.05, .wait_ms = 0.0, .frames = 1});
  check(has(idle.describe(10.0, "FSR 4.1.2"),
            ", mod CPU 0.35 ms (FSR commands 0.20, flush 0.10, submit 0.05, waiting for the GPU 0.00)"),
        "a wait of zero is printed as 0.00");

  FrameTimes game;
  game.add_frame(FrameMode::GameFsr, 12.5);
  game.add_fsr_gpu(3.0, 1);
  game.add_handover(4.0, 1);
  game.add_mod_cpu(0.5);
  game.add_mod_cpu_parts({.commands_ms = 0.2, .flush_ms = 0.2, .submit_ms = 0.1, .wait_ms = 0.1, .frames = 1});
  const std::string g = game.describe(10.0, "");
  check(has(g, "last 10 s: the game's FSR 1.0 12.5 ms a frame (80 fps, 1 frames)"), "the game's FSR 1.0 alone");
  check(!has(g, "GPU") && !has(g, "hand-over") && !has(g, "CPU") && !has(g, "FSR commands"),
        "the mod's costs only show next to its frames");

  if (g_failures) return 1;
  std::puts("timing_test: ok");
  return 0;
}
