#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "config.h"

using cotw::Config;
using cotw::UpscalerChoice;

static int g_failures = 0;

static void check(bool ok, const char* what) {
  if (!ok) {
    std::fprintf(stderr, "FAIL: %s\n", what);
    ++g_failures;
  }
}

static Config parse(const std::string& text, std::vector<std::string>& problems) {
  problems.clear();
  return cotw::parse_config(text, problems);
}

static bool is_default(const Config& c) {
  const Config d;
  return c.upscaler == d.upscaler && c.toggle_key == d.toggle_key && c.flip_jitter_y == d.flip_jitter_y &&
         c.mip_bias_offset == d.mip_bias_offset;
}

static int key_of(const std::string& v) {
  std::vector<std::string> p;
  Config c = parse("toggle_key = " + v, p);
  return p.empty() ? c.toggle_key : -1;
}

static void test_defaults() {
  std::vector<std::string> p;
  check(is_default(parse("", p)) && p.empty(), "empty text gives defaults and no problems");
  check(is_default(parse("\n\n  \n", p)) && p.empty(), "blank lines give defaults");
  const Config d;
  check(d.toggle_key == 0x79 /* F10 */ && d.upscaler == UpscalerChoice::Auto && !d.flip_jitter_y && d.mip_bias_offset == -1.0f,
        "default values are as documented");
}

static void test_upscaler() {
  std::vector<std::string> p;
  check(parse("upscaler = fsr3", p).upscaler == UpscalerChoice::Fsr3 && p.empty(), "upscaler fsr3");
  check(parse("upscaler = FSR3", p).upscaler == UpscalerChoice::Fsr3 && p.empty(), "upscaler value is case-insensitive");
  check(parse("upscaler = AUTO", p).upscaler == UpscalerChoice::Auto && p.empty(), "upscaler auto");
  check(parse("upscaler = dlss", p).upscaler == UpscalerChoice::Auto && p.size() == 1, "bad upscaler is a problem");
}

static void test_toggle_key() {
  check(key_of("End") == 0x23, "End");
  check(key_of("home") == 0x24, "Home");
  check(key_of("Insert") == 0x2D, "Insert");
  check(key_of("DELETE") == 0x2E, "Delete");
  check(key_of("PageUp") == 0x21, "PageUp");
  check(key_of("PageDown") == 0x22, "PageDown");
  check(key_of("Pause") == 0x13, "Pause");
  check(key_of("ScrollLock") == 0x91, "ScrollLock");
  check(key_of("F1") == 0x70, "F1");
  check(key_of("f12") == 0x7B, "F12");
  check(key_of("q") == 'Q', "letter");
  check(key_of("7") == '7', "digit");
  check(key_of("0x23") == 0x23, "hex code");
  check(key_of("0X7b") == 0x7B, "hex code upper-case prefix");
  check(key_of("35") == 35, "decimal code");
  check(key_of("254") == 254, "highest code");
  check(key_of("1") == '1', "a single digit is the digit key, not code 1");
  std::vector<std::string> p;
  for (const char* bad : {"F13", "F0", "255", "0x0", "0x100", "-5", "Space", "", "%", "12x"}) {
    Config c = parse(std::string("toggle_key = ") + bad, p);
    check(p.size() == 1 && c.toggle_key == Config{}.toggle_key,
          (std::string("bad toggle_key rejected: ") + bad).c_str());
  }
}

static void test_flip() {
  std::vector<std::string> p;
  for (const char* t : {"true", "1", "yes", "on", "TRUE", "On"})
    check(parse(std::string("flip_jitter_y = ") + t, p).flip_jitter_y && p.empty(), t);
  for (const char* f : {"false", "0", "no", "off", "No"})
    check(!parse(std::string("flip_jitter_y = ") + f, p).flip_jitter_y && p.empty(), f);
  check(!parse("flip_jitter_y = maybe", p).flip_jitter_y && p.size() == 1, "bad flip_jitter_y is a problem");
}

static void test_mip() {
  std::vector<std::string> p;
  check(parse("mip_bias_offset = -0.5", p).mip_bias_offset == -0.5f && p.empty(), "mip -0.5");
  check(parse("mip_bias_offset = 0", p).mip_bias_offset == 0.0f && p.empty(), "mip 0");
  check(parse("mip_bias_offset = -2.0", p).mip_bias_offset == -2.0f && p.empty(), "mip -2");
  for (const char* bad : {"-2.5", "0.5", "abc", "", "nan", "inf", "-1.0x", "1,5"}) {
    Config c = parse(std::string("mip_bias_offset = ") + bad, p);
    check(p.size() == 1 && c.mip_bias_offset == -1.0f, (std::string("bad mip_bias_offset rejected: ") + bad).c_str());
  }
}

static void test_syntax() {
  std::vector<std::string> p;
  Config c = parse("; comment\n# also\n[section]\n  FLIP_Jitter_Y  =  yes  ; inline\nupscaler=fsr3\n", p);
  check(c.flip_jitter_y && c.upscaler == UpscalerChoice::Fsr3 && p.empty(), "comments, section, case, spacing");

  c = parse("\xEF\xBB\xBF" "toggle_key = Home\r\nflip_jitter_y = on\r\n", p);
  check(c.toggle_key == 0x24 && c.flip_jitter_y && p.empty(), "BOM and CRLF");

  c = parse("toggle_key = Home", p);
  check(c.toggle_key == 0x24 && p.empty(), "no trailing newline");

  c = parse("; one\nbogus = 1\nupscaler = x\nnot a setting\n", p);
  check(is_default(c) && p.size() == 3, "unknown key, bad value, and a line with no = are each one problem");
  check(p.size() == 3 && p[0].find("line 2") != std::string::npos && p[1].find("line 3") != std::string::npos &&
            p[2].find("line 4") != std::string::npos,
        "problems name their line numbers");

  c = parse("toggle_key = Home\nmip_bias_offset = 9\nflip_jitter_y = true\n", p);
  check(c.toggle_key == 0x24 && c.flip_jitter_y && c.mip_bias_offset == -1.0f && p.size() == 1,
        "a bad line does not stop the others");
}

static void test_shipped_ini() {
  std::string here = __FILE__;
  std::string dir = here.substr(0, here.find_last_of("\\/") + 1);
  std::ifstream in(dir + "../cotw-fsr.ini", std::ios::binary);
  check(in.good(), "cotw-fsr.ini is found next to the sources");
  if (!in.good()) return;
  std::stringstream ss;
  ss << in.rdbuf();
  std::vector<std::string> p;
  Config c = parse(ss.str(), p);
  check(p.empty(), "shipped ini has no problems");
  check(is_default(c), "shipped ini parses to the defaults");
  for (const char* key : {"upscaler", "toggle_key", "flip_jitter_y", "mip_bias_offset"})
    check(ss.str().find(std::string("\n") + key + " =") != std::string::npos, key);
}

int main() {
  test_defaults();
  test_upscaler();
  test_toggle_key();
  test_flip();
  test_mip();
  test_syntax();
  test_shipped_ini();
  if (g_failures) return 1;
  std::puts("config_test: ok");
  return 0;
}
