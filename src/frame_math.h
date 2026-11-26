#pragma once

// Pure helpers that turn what the game hands the GPU into what FSR asks for. No D3D here, so tests can run them.
#include <cstddef>
#include <cstdint>
#include <optional>

namespace cotw::math {

struct Float2 {
  float x;
  float y;
};

// The DXBC container checksum, bytes 4..20 of a compiled shader. False when the blob is not a DXBC container.
bool dxbc_checksum(const void* blob, std::size_t size, std::uint8_t out[16]);

// TAA cb1[0].xy holds the frame's jitter as (Halton - 0.5) * 2. FSR wants the offset that was applied, in pixels.
// The game adds it to NDC on both axes, and NDC y points up while pixel y points down, so y flips by default;
// `flip_y` undoes that for the in-game check of the sign.
Float2 fsr_jitter(float cb_x, float cb_y, bool flip_y);

struct DepthRange {
  float near_m;
  float far_m;
};

// TAA cb1[0].zw = (a, b) with linear depth = 1 / (d * a + b) and reversed Z (d = 1 near, d = 0 far), so
// near = 1 / (a + b) and far = 1 / b. Nothing when the pair does not describe 0 < near < far.
std::optional<DepthRange> depth_range(float a, float b);

// Vertical field of view in radians from a perspective ViewProj, 16 floats as stored in the constant buffer.
// Works for either matrix layout: the layout is the one whose x and y scales match `aspect` (render width / height).
// Nothing when neither layout looks like a perspective projection with that aspect.
std::optional<float> vertical_fov(const float m[16], float aspect);

// The game biases its scene samplers by about log2(render / display); AMD asks for one more -1. Samplers with
// no negative bias (full-screen passes, HUD) are left alone.
float adjust_mip_bias(float game_bias, float offset);

}  // namespace cotw::math
