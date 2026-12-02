// Host-side test for keeloq_decoder.h.
// Build and run:  clang++ -std=c++17 -Wall -Wextra -O1 firmware/test/decoder_test.cpp -o /tmp/kq_test && /tmp/kq_test
//
// Waveforms follow the Flipper Zero KeeLoq encoder (lib/subghz/protocols/keeloq.c):
// 11 x (high TE, low TE), high TE + low 10 TE header, 64 bits LSB-first,
// a status bit, then high TE + low 40 TE.
#include <cstdio>
#include <cstdlib>
#include <random>
#include <vector>

#include "../smilo_bridge/keeloq_decoder.h"

struct Pulse {
  bool high;
  int us;
};

struct Opts {
  int te = 400;
  int skew = 0;          // added to highs, removed from lows (receiver stretch)
  int jitter = 0;        // +/- uniform random per pulse
  int dataBits = 64;     // bits of the key actually sent
  int statusBits = 1;    // extra bits before the end marker
};

static std::mt19937 rng(1234);

static void push(std::vector<Pulse>& v, bool high, int us, const Opts& o) {
  int d = us + (high ? o.skew : -o.skew);
  if (o.jitter) d += std::uniform_int_distribution<int>(-o.jitter, o.jitter)(rng);
  if (d < 1) d = 1;
  v.push_back({high, d});
}

static void frame(std::vector<Pulse>& v, uint32_t fix, uint32_t hop, const Opts& o) {
  const uint64_t key = ((uint64_t)fix << 32) | hop;
  const int te = o.te;
  for (int i = 0; i < 11; i++) {
    push(v, true, te, o);
    push(v, false, te, o);
  }
  push(v, true, te, o);
  push(v, false, te * 10, o);
  auto bit = [&](bool one) {
    push(v, true, one ? te : 2 * te, o);
    push(v, false, one ? 2 * te : te, o);
  };
  for (int i = 0; i < o.dataBits; i++) bit((key >> i) & 1);
  for (int i = 0; i < o.statusBits; i++) bit(true);
  // End marker. Its low merges with the guard gap.
  if (o.statusBits > 0 || o.dataBits < 64) {
    push(v, true, te, o);
  } else {
    // Exactly 64 bits, no status: the 64th bit's low merges with the gap.
    v.pop_back();
  }
  push(v, false, te * 40, o);
}

static void noise(std::vector<Pulse>& v, int n) {
  // Superhet receivers emit random toggles with no carrier present.
  bool level = !v.empty() ? !v.back().high : true;
  for (int i = 0; i < n; i++) {
    v.push_back({level, std::uniform_int_distribution<int>(30, 3000)(rng)});
    level = !level;
  }
  if (!v.empty() && v.back().high) v.push_back({false, 2000});
}

static std::vector<KeeloqFrame> run(const std::vector<Pulse>& v) {
  KeeloqDecoder d;
  std::vector<KeeloqFrame> got;
  KeeloqFrame f{};
  for (const auto& p : v)
    if (d.feed(p.high, (uint32_t)p.us, f)) got.push_back(f);
  return got;
}

static int failures = 0;

static void expect(const char* name, const std::vector<KeeloqFrame>& got, size_t n,
                   uint32_t fix, uint32_t hop) {
  bool ok = got.size() == n;
  for (const auto& f : got) ok = ok && f.fix == fix && f.hop == hop;
  std::printf("%-40s %s  (frames=%zu", name, ok ? "PASS" : "FAIL", got.size());
  if (!got.empty())
    std::printf(" fix=%08X hop=%08X te=%u skew=%d bits=%u", got[0].fix, got[0].hop,
                got[0].te, got[0].skew, got[0].bits);
  std::printf(")\n");
  if (!ok) failures++;
}

int main() {
  const uint32_t FIX = 0x2ABCDEF1;  // button 2, serial 0xABCDEF1
  const uint32_t HOP = 0x9E3779B9;

  {
    std::vector<Pulse> v;
    frame(v, FIX, HOP, {});
    expect("clean TE=400", run(v), 1, FIX, HOP);
  }
  {
    std::vector<Pulse> v;
    Opts o;
    o.skew = 120;
    frame(v, FIX, HOP, o);
    expect("highs stretched +120us", run(v), 1, FIX, HOP);
  }
  {
    std::vector<Pulse> v;
    Opts o;
    o.skew = -100;
    frame(v, FIX, HOP, o);
    expect("highs shortened -100us", run(v), 1, FIX, HOP);
  }
  {
    std::vector<Pulse> v;
    Opts o;
    o.te = 200;
    frame(v, FIX, HOP, o);
    expect("fast TE=200", run(v), 1, FIX, HOP);
  }
  {
    std::vector<Pulse> v;
    Opts o;
    o.te = 430;
    o.jitter = 70;
    o.skew = 60;
    for (int i = 0; i < 20; i++) frame(v, FIX, HOP, o);
    expect("20 frames, TE=430 jitter+-70 skew+60", run(v), 20, FIX, HOP);
  }
  {
    std::vector<Pulse> v;
    noise(v, 3000);
    frame(v, FIX, HOP, {});
    noise(v, 3000);
    frame(v, FIX, HOP, {});
    noise(v, 3000);
    expect("frames inside receiver noise", run(v), 2, FIX, HOP);
  }
  {
    std::vector<Pulse> v;
    Opts o;
    o.statusBits = 0;
    frame(v, FIX, HOP, o);
    expect("exactly 64 bits, no status bits", run(v), 1, FIX, HOP);
  }
  {
    std::vector<Pulse> v;
    Opts o;
    o.statusBits = 2;
    frame(v, FIX, HOP, o);
    expect("64 + 2 status bits + end marker", run(v), 1, FIX, HOP);
  }
  {
    std::vector<Pulse> v;
    Opts o;
    o.dataBits = 40;
    o.statusBits = 0;
    frame(v, FIX, HOP, o);
    expect("truncated 40-bit frame rejected", run(v), 0, FIX, HOP);
  }
  {
    std::vector<Pulse> v;
    noise(v, 200000);
    expect("200k noise pulses: no false frames", run(v), 0, FIX, HOP);
  }

  std::printf("\n%s\n", failures ? "SOME TESTS FAILED" : "ALL TESTS PASSED");
  return failures ? 1 : 0;
}
