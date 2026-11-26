#include "config.h"

#include <windows.h>

#include <share.h>

#include <charconv>
#include <cmath>
#include <cstdio>
#include <string>

#include "log.h"

namespace cotw {
namespace {

constexpr std::size_t kMaxIniBytes = 64 * 1024;

std::string_view trim(std::string_view s) {
  constexpr std::string_view ws = " \t\r\n";
  auto b = s.find_first_not_of(ws);
  if (b == std::string_view::npos) return {};
  return s.substr(b, s.find_last_not_of(ws) - b + 1);
}

std::string lower(std::string_view s) {
  std::string out(s);
  for (char& c : out)
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  return out;
}

bool parse_bool(std::string_view v, bool& out) {
  const std::string s = lower(v);
  if (s == "true" || s == "1" || s == "yes" || s == "on") return out = true, true;
  if (s == "false" || s == "0" || s == "no" || s == "off") return out = false, true;
  return false;
}

bool parse_float(std::string_view v, float& out) {
  float f = 0;
  auto r = std::from_chars(v.data(), v.data() + v.size(), f);
  if (r.ec != std::errc() || r.ptr != v.data() + v.size() || !std::isfinite(f)) return false;
  out = f;
  return true;
}

bool parse_key(std::string_view v, int& out) {
  const std::string s = lower(v);
  struct Named {
    const char* name;
    int vk;
  };
  static constexpr Named kNames[] = {{"end", VK_END},     {"home", VK_HOME},     {"insert", VK_INSERT},
                                     {"delete", VK_DELETE}, {"pageup", VK_PRIOR}, {"pagedown", VK_NEXT},
                                     {"pause", VK_PAUSE},  {"scrolllock", VK_SCROLL}};
  for (const auto& n : kNames)
    if (s == n.name) return out = n.vk, true;
  if (s.size() >= 2 && s.size() <= 3 && s[0] == 'f') {
    int n = 0;
    auto r = std::from_chars(s.data() + 1, s.data() + s.size(), n);
    if (r.ec == std::errc() && r.ptr == s.data() + s.size() && n >= 1 && n <= 12) return out = VK_F1 + n - 1, true;
    return false;
  }
  if (s.size() == 1) {
    if (s[0] >= 'a' && s[0] <= 'z') return out = s[0] - 'a' + 'A', true;
    if (s[0] >= '0' && s[0] <= '9') return out = s[0], true;
    return false;
  }
  int n = 0;
  std::from_chars_result r{};
  if (s.size() > 2 && s[0] == '0' && s[1] == 'x')
    r = std::from_chars(s.data() + 2, s.data() + s.size(), n, 16);
  else
    r = std::from_chars(s.data(), s.data() + s.size(), n);
  if (r.ec != std::errc() || r.ptr != s.data() + s.size() || n < 1 || n > 254) return false;
  out = n;
  return true;
}

void report(std::vector<std::string>& problems, int line, const std::string& what) {
  problems.push_back("cotw-fsr.ini line " + std::to_string(line) + ": " + what);
}

}  // namespace

Config parse_config(std::string_view text, std::vector<std::string>& problems) {
  Config cfg;
  if (text.size() >= 3 && text.substr(0, 3) == "\xEF\xBB\xBF") text.remove_prefix(3);

  int line_no = 0;
  while (!text.empty()) {
    const auto nl = text.find('\n');
    std::string_view line = text.substr(0, nl);
    text = nl == std::string_view::npos ? std::string_view{} : text.substr(nl + 1);
    ++line_no;

    line = trim(line);
    if (line.empty() || line[0] == ';' || line[0] == '#' || line[0] == '[') continue;

    const auto eq = line.find('=');
    if (eq == std::string_view::npos) {
      report(problems, line_no, "expected \"key = value\", ignored: " + std::string(line));
      continue;
    }
    const std::string key = lower(trim(line.substr(0, eq)));
    std::string_view value = line.substr(eq + 1);
    value = trim(value.substr(0, value.find(';')));

    if (key == "upscaler") {
      const std::string v = lower(value);
      if (v == "auto") cfg.upscaler = UpscalerChoice::Auto;
      else if (v == "fsr3") cfg.upscaler = UpscalerChoice::Fsr3;
      else report(problems, line_no, "upscaler must be auto or fsr3, not \"" + std::string(value) + "\"; kept the default");
    } else if (key == "toggle_key") {
      int vk = 0;
      if (parse_key(value, vk)) cfg.toggle_key = vk;
      else report(problems, line_no, "toggle_key \"" + std::string(value) + "\" is not a key name or a code from 1 to 254; kept the default");
    } else if (key == "flip_jitter_y") {
      bool b = false;
      if (parse_bool(value, b)) cfg.flip_jitter_y = b;
      else report(problems, line_no, "flip_jitter_y must be true or false, not \"" + std::string(value) + "\"; kept the default");
    } else if (key == "mip_bias_offset") {
      float f = 0;
      if (parse_float(value, f) && f >= -2.0f && f <= 0.0f) cfg.mip_bias_offset = f;
      else report(problems, line_no, "mip_bias_offset must be a number from -2.0 to 0.0, not \"" + std::string(value) + "\"; kept the default");
    } else {
      report(problems, line_no, "unknown setting \"" + key + "\", ignored");
    }
  }
  return cfg;
}

Config load_config(std::vector<std::string>& problems) {
  const std::wstring folder = module_folder();
  if (folder.empty()) {
    problems.push_back("cotw-fsr.ini: could not find the mod's folder; using the defaults");
    return {};
  }
  const std::wstring path = folder + L"cotw-fsr.ini";

  FILE* f = _wfsopen(path.c_str(), L"rb", _SH_DENYNO);
  if (!f) {
    if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) return {};
    problems.push_back("cotw-fsr.ini could not be opened; using the defaults");
    return {};
  }
  std::string data(kMaxIniBytes + 1, '\0');
  const std::size_t got = std::fread(data.data(), 1, data.size(), f);
  const bool err = std::ferror(f) != 0;
  std::fclose(f);
  if (err) {
    problems.push_back("cotw-fsr.ini could not be read; using the defaults");
    return {};
  }
  if (got > kMaxIniBytes) {
    problems.push_back("cotw-fsr.ini is larger than 64 KB; using the defaults");
    return {};
  }
  data.resize(got);
  return parse_config(data, problems);
}

}  // namespace cotw
