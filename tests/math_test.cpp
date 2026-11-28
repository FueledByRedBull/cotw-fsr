#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <vector>

#include "frame_math.h"

using namespace cotw::math;

static int g_failures = 0;

static void check(bool ok, const char* what) {
  if (!ok) {
    std::fprintf(stderr, "FAIL: %s\n", what);
    ++g_failures;
  }
}

constexpr double kPi = 3.14159265358979323846;
constexpr double kDeg = kPi / 180.0;

struct Mat {
  double a[4][4] = {};
};

static Mat mul(const Mat& x, const Mat& y) {
  Mat r;
  for (int i = 0; i < 4; ++i)
    for (int j = 0; j < 4; ++j)
      for (int k = 0; k < 4; ++k) r.a[i][j] += x.a[i][k] * y.a[k][j];
  return r;
}

// Row-vector convention (clip = v * M): rows of the upper 3x3 are the images of the x, y, z axes.
static Mat make_view(double yaw, double pitch, const double eye[3]) {
  const double cy = std::cos(yaw), sy = std::sin(yaw), cp = std::cos(pitch), sp = std::sin(pitch);
  const double fwd[3] = {sy * cp, sp, cy * cp};
  const double right[3] = {cy, 0, -sy};
  const double up[3] = {-sy * sp, cp, -cy * sp};
  const double* axes[3] = {right, up, fwd};
  Mat v;
  for (int j = 0; j < 3; ++j) {
    for (int i = 0; i < 3; ++i) v.a[i][j] = axes[j][i];
    v.a[3][j] = -(eye[0] * axes[j][0] + eye[1] * axes[j][1] + eye[2] * axes[j][2]);
  }
  v.a[3][3] = 1;
  return v;
}

static Mat make_proj(double fov, double aspect, double jx, double jy) {
  const double f = 1.0 / std::tan(fov / 2), n = 0.01, far_z = 40000.0;
  Mat p;
  p.a[0][0] = f / aspect;
  p.a[1][1] = f;
  p.a[2][2] = n / (n - far_z);  // reversed Z
  p.a[2][3] = 1;
  p.a[3][2] = -far_z * n / (n - far_z);
  p.a[2][0] = jx;
  p.a[2][1] = jy;
  return p;
}

static void flatten(const Mat& m, bool transpose, float out[16]) {
  for (int i = 0; i < 4; ++i)
    for (int j = 0; j < 4; ++j) out[i * 4 + j] = static_cast<float>(transpose ? m.a[j][i] : m.a[i][j]);
}

static void test_checksum() {
  std::vector<std::uint8_t> blob(64);
  std::memcpy(blob.data(), "DXBC", 4);
  for (int i = 4; i < 64; ++i) blob[i] = static_cast<std::uint8_t>(i * 3);
  std::uint8_t out[16] = {};
  check(dxbc_checksum(blob.data(), blob.size(), out), "DXBC blob accepted");
  check(std::memcmp(out, blob.data() + 4, 16) == 0, "checksum is bytes 4..20");
  check(dxbc_checksum(blob.data(), 32, out), "exactly 32 bytes accepted");
  check(!dxbc_checksum(blob.data(), 31, out), "short blob rejected");
  blob[0] = 'X';
  check(!dxbc_checksum(blob.data(), blob.size(), out), "non-DXBC rejected");
  check(!dxbc_checksum(nullptr, 64, out), "null rejected");
}

static void test_jitter() {
  Float2 j = fsr_jitter(0.5f, 0.25f, false);
  check(j.x == 0.25f && j.y == -0.125f, "jitter default flips y");
  j = fsr_jitter(-0.5f, -0.25f, true);
  check(j.x == -0.25f && j.y == -0.125f, "jitter with flip_y keeps y sign");
}

static void test_depth() {
  auto r = depth_range(100.0f, 2.5e-05f);
  check(r.has_value(), "game depth values accepted");
  if (r) {
    check(std::fabs(r->near_m - 0.01f) < 1e-4f, "near is about 0.01");
    check(std::fabs(r->far_m - 40000.0f) < 1.0f, "far is 40000");
  }
  const float nan = std::numeric_limits<float>::quiet_NaN();
  check(!depth_range(100.0f, 0.0f), "zero b rejected");
  check(!depth_range(0.0f, 0.0f), "zero pair rejected");
  check(!depth_range(-100.0f, 2.5e-05f), "negative near rejected");
  check(!depth_range(100.0f, -2.5e-05f), "negative far rejected");
  check(!depth_range(nan, 2.5e-05f), "NaN a rejected");
  check(!depth_range(100.0f, nan), "NaN b rejected");
  check(!depth_range(std::numeric_limits<float>::infinity(), 1.0f), "infinite a rejected");
  check(!depth_range(-2.0f, 1.0f), "negative a + b rejected");
  check(!depth_range(-0.5f, 1.0f), "near beyond far rejected");
}

static void test_fov() {
  const double eye[3] = {120.5, 33.0, -48.25};
  const double aspect = 1715.0 / 964.0;
  const double fovs[] = {60.0, 90.0, 12.0};
  for (double deg : fovs) {
    for (bool transpose : {false, true}) {
      const Mat vp = mul(make_view(37.0 * kDeg, -12.0 * kDeg, eye), make_proj(deg * kDeg, aspect, 1.2e-3, -0.9e-3));
      float m[16];
      flatten(vp, transpose, m);
      auto fov = vertical_fov(m, static_cast<float>(aspect));
      char what[96];
      std::snprintf(what, sizeof what, "fov %.0f deg, %s layout", deg, transpose ? "transposed" : "row-major");
      check(fov.has_value() && std::fabs(*fov / kDeg - deg) < 0.5, what);
    }
  }

  float m[16];
  flatten(mul(make_view(200.0 * kDeg, 20.0 * kDeg, eye), make_proj(75.0 * kDeg, aspect, 0, 0)), false, m);
  auto fov = vertical_fov(m, static_cast<float>(aspect));
  check(fov.has_value() && std::fabs(*fov / kDeg - 75.0) < 0.5, "fov with a different view direction");

  check(!vertical_fov(m, 1.0f), "wrong aspect rejected");
  check(!vertical_fov(m, 0.0f), "zero aspect rejected");

  // A spotting scope zooms past the 5.65 degrees of the game's rifle scopes.
  for (double deg : {2.0, 1.0, 0.2}) {
    for (bool transpose : {false, true}) {
      flatten(mul(make_view(37.0 * kDeg, -12.0 * kDeg, eye), make_proj(deg * kDeg, aspect, 1.2e-3, -0.9e-3)),
              transpose, m);
      const auto narrow = vertical_fov(m, static_cast<float>(aspect));
      char what[96];
      std::snprintf(what, sizeof what, "fov %.1f deg, %s layout, %s", deg, transpose ? "transposed" : "row-major",
                    deg < 0.5 ? "rejected" : "accepted");
      check(deg < 0.5 ? !narrow : narrow.has_value() && std::fabs(*narrow / kDeg - deg) < 1e-3, what);
      std::snprintf(what, sizeof what, "fov %.1f deg, %s layout: wrong aspect rejected", deg,
                    transpose ? "transposed" : "row-major");
      check(!vertical_fov(m, static_cast<float>(aspect * 1.03)), what);
      std::snprintf(what, sizeof what, "fov %.1f deg, %s layout: aspect 1%% off accepted", deg,
                    transpose ? "transposed" : "row-major");
      check(deg < 0.5 || vertical_fov(m, static_cast<float>(aspect * 1.01)).has_value(), what);
    }
  }

  float ident[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
  check(!vertical_fov(ident, 1.0f), "identity rejected");
  float zeros[16] = {};
  check(!vertical_fov(zeros, 1.0f), "zero matrix rejected");

  Mat ortho;
  ortho.a[0][0] = 2.0 / 100.0;
  ortho.a[1][1] = 2.0 / 56.25;
  ortho.a[2][2] = 1.0 / 1000.0;
  ortho.a[3][3] = 1;
  ortho.a[3][2] = 0.5;
  for (bool transpose : {false, true}) {
    flatten(ortho, transpose, m);
    check(!vertical_fov(m, 100.0f / 56.25f), "orthographic rejected");
  }

  float junk[16];
  for (int i = 0; i < 16; ++i) junk[i] = static_cast<float>((i * 7919) % 13) - 6.0f;
  check(!vertical_fov(junk, 1.78f), "garbage rejected");
  float nanm[16];
  flatten(mul(make_view(0, 0, eye), make_proj(60 * kDeg, aspect, 0, 0)), false, nanm);
  nanm[5] = std::numeric_limits<float>::quiet_NaN();
  check(!vertical_fov(nanm, static_cast<float>(aspect)), "NaN matrix rejected");
}

static void test_mip() {
  check(adjust_mip_bias(-0.5f, -1.0f) == -1.5f, "negative bias gets the offset");
  check(adjust_mip_bias(0.0f, -1.0f) == 0.0f, "zero bias unchanged");
  check(adjust_mip_bias(0.75f, -1.0f) == 0.75f, "positive bias unchanged");
  check(adjust_mip_bias(-0.5f, 0.0f) == -0.5f, "zero offset changes nothing");
}

int main() {
  test_checksum();
  test_jitter();
  test_depth();
  test_fov();
  test_mip();
  if (g_failures) return 1;
  std::puts("math_test: ok");
  return 0;
}
