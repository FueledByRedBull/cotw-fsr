#include "frame_math.h"

#include <cmath>
#include <cstring>

namespace cotw::math {
namespace {

float length3(const float v[4]) { return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]); }

struct Candidate {
  float fov;
  float aspect_error;
};

// Row `i` (by_column false) or column `i` (by_column true) of the 4x4 matrix.
void line_of(const float m[16], bool by_column, int i, float out[4]) {
  for (int k = 0; k < 4; ++k) out[k] = by_column ? m[k * 4 + i] : m[i * 4 + k];
}

std::optional<Candidate> try_layout(const float m[16], bool by_column, float aspect) {
  float x[4], y[4], w[4];
  line_of(m, by_column, 0, x);
  line_of(m, by_column, 1, y);
  line_of(m, by_column, 3, w);
  const float sx = length3(x), sy = length3(y), sw = length3(w);
  if (!std::isfinite(sx) || !std::isfinite(sy) || !std::isfinite(sw) || sx <= 0 || sy <= 0 || sw <= 0)
    return std::nullopt;

  const float error = std::fabs(sx / sy * aspect - 1.0f);
  if (error > 0.02f) return std::nullopt;
  const float fov = 2.0f * std::atan(sw / sy);
  constexpr float kDeg = 3.14159265358979f / 180.0f;
  if (!(fov > 5.0f * kDeg && fov < 150.0f * kDeg)) return std::nullopt;
  return Candidate{fov, error};
}

}  // namespace

bool dxbc_checksum(const void* blob, std::size_t size, std::uint8_t out[16]) {
  if (!blob || size < 32 || std::memcmp(blob, "DXBC", 4) != 0) return false;
  std::memcpy(out, static_cast<const std::uint8_t*>(blob) + 4, 16);
  return true;
}

Float2 fsr_jitter(float cb_x, float cb_y, bool flip_y) {
  return {cb_x / 2.0f, flip_y ? cb_y / 2.0f : -cb_y / 2.0f};
}

std::optional<DepthRange> depth_range(float a, float b) {
  const float near_m = 1.0f / (a + b);
  const float far_m = 1.0f / b;
  if (!std::isfinite(near_m) || !std::isfinite(far_m) || !(near_m > 0.0f) || !(near_m < far_m)) return std::nullopt;
  return DepthRange{near_m, far_m};
}

std::optional<float> vertical_fov(const float m[16], float aspect) {
  if (!m || !std::isfinite(aspect) || aspect <= 0.0f) return std::nullopt;
  const auto rows = try_layout(m, false, aspect);
  const auto cols = try_layout(m, true, aspect);
  if (rows && cols) return rows->aspect_error <= cols->aspect_error ? rows->fov : cols->fov;
  if (rows) return rows->fov;
  if (cols) return cols->fov;
  return std::nullopt;
}

float adjust_mip_bias(float game_bias, float offset) { return game_bias < 0.0f ? game_bias + offset : game_bias; }

}  // namespace cotw::math
