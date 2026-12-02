// Analyze a "REC raw" dump from the bridge's serial log on the Mac, using the
// same fixed-code analyzer as the firmware.
//
// Build: clang++ -std=c++17 -O1 firmware/test/rec_analyze.cpp -o /tmp/rec_analyze
// Use:   /tmp/rec_analyze < terminal.log      (uses the LAST "REC raw" block)
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

#include "../smilo_bridge/fixedcode.h"

int main() {
  std::vector<std::string> lines;
  for (std::string l; std::getline(std::cin, l);) lines.push_back(l);

  int start = -1;
  for (int i = (int)lines.size() - 1; i >= 0; i--)
    if (lines[i].find("REC raw") != std::string::npos) {
      start = i + 1;
      break;
    }
  if (start < 0) {
    std::puts("no 'REC raw' block found");
    return 1;
  }

  std::vector<FcPulse> p;
  for (size_t i = start; i < lines.size(); i++) {
    if (lines[i].find("REC: end") != std::string::npos) break;
    const char* s = lines[i].c_str();
    char* end;
    for (;;) {
      while (*s && *s != '+' && *s != '-') s++;
      if (!*s) break;
      const long v = std::strtol(s, &end, 10);
      if (end == s) { s++; continue; }
      s = end;
      if (v == 0) continue;
      p.push_back({v > 0, (uint16_t)(v > 0 ? v : -v)});
    }
  }
  std::printf("parsed %zu pulses\n", p.size());
  if (p.empty()) return 1;

  // Width histogram per level.
  const int edges[] = {0, 80, 150, 250, 400, 600, 1000, 1500, 3000, 100000};
  std::puts("width       highs  lows");
  for (int b = 0; b < 9; b++) {
    int h = 0, l = 0;
    for (auto& x : p)
      if (x.us >= edges[b] && x.us < edges[b + 1]) (x.high ? h : l)++;
    std::printf("%5d-%-6d %5d %5d\n", edges[b], edges[b + 1], h, l);
  }

  FixedCode fc{};
  FcResult r{};
  const char* err = nullptr;
  if (fc_analyze(p.data(), (uint16_t)p.size(), fc, &err, &r)) {
    uint32_t bits = 0;
    FcStyle st;
    const int nb = fc_guess_bits(fc, bits, &st);
    std::printf("DECODED: %d identical frames, base=%uus, skew=%+dus, %u pulses\n", r.frames,
                fc.base_us, r.skew, fc.count);
    if (nb > 0)
      std::printf("  %s %d bits = 0x%0*X (%u)\n",
                  st == FC_STYLE_LOW_FIRST ? "low-first" : "high-first", nb, (nb + 3) / 4, bits, bits);
    std::printf("  units:");
    for (int k = 0; k < fc.count; k++) std::printf(k == fc.count - 1 ? " | gap %u" : " %u", fc.units[k]);
    std::puts("");
  } else {
    std::printf("NOT DECODED: %s\n", err ? err : "?");
  }
  return 0;
}
