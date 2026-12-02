// Host-side test for fixedcode.h.
// Build & run: clang++ -std=c++17 -Wall -Wextra -O1 firmware/test/fixedcode_test.cpp -o /tmp/fc_test && /tmp/fc_test
//
// Simulates PT2262 / EV1527-style fixed-code remotes (the family the Cuppon
// SN-32 "Fix Code" belongs to): a frame of short/long pulses repeated several
// times per press, with a long sync gap between repeats, plus receiver skew,
// jitter, and noise around the burst.
#include <cstdio>
#include <cstring>
#include <random>
#include <vector>

#include "../smilo_bridge/fixedcode.h"

static std::mt19937 rng(777);

struct Opts {
  int base = 350;   // PT2262 alpha ~ 350 us at typical resistor values
  int skew = 0;     // added to highs, removed from lows
  int jitter = 0;   // +/- per pulse
};

// Jitter is applied to EDGES, as a receiver's data slicer does: each edge
// moves by up to +-jitter/2, so one pulse is off by at most +-jitter, and so
// is the sum of two adjacent pulses (it also spans just two edges).
static int edgeOff = 0;
static void push(std::vector<FcPulse>& v, bool high, int us, const Opts& o) {
  int d = us + (high ? o.skew : -o.skew);
  if (o.jitter) {
    const int e = std::uniform_int_distribution<int>(-o.jitter / 2, o.jitter / 2)(rng);
    d += e - edgeOff;
    edgeOff = e;
  }
  if (d < 1) d = 1;
  if (d > 65535) d = 65535;
  v.push_back({high, (uint16_t)d});
}

// PT2262: each tri-state symbol is 2 pulse pairs. "0" = short/long short/long,
// "1" = long/short long/short. 12 data symbols + a sync bit (short high, 31x
// long low). We encode a 24-bit-ish address/data code as 12 symbols.
static void pt2262Frame(std::vector<FcPulse>& v, uint32_t code, const Opts& o) {
  const int s = o.base, l = o.base * 3;
  for (int i = 11; i >= 0; i--) {
    const int bit = (code >> i) & 1;
    for (int half = 0; half < 2; half++) {
      if (bit) {  // long/short
        push(v, true, l, o);
        push(v, false, s, o);
      } else {  // short/long
        push(v, true, s, o);
        push(v, false, l, o);
      }
    }
  }
  // Sync: short high, long low gap (~31 base units).
  push(v, true, s, o);
  push(v, false, o.base * 31, o);
}

static void noise(std::vector<FcPulse>& v, int n) {
  for (int i = 0; i < n; i++) {
    const bool high = (i & 1) == 0;
    v.push_back({high, (uint16_t)std::uniform_int_distribution<int>(40, 5000)(rng)});
  }
}

// Real capture: Axis FHT-7901 remote (PT2262, ~150 us) through a WL101-341,
// recorded with the bridge's 'rec' command. Note the slicer settling ramp
// after every 4.7 ms gap: +530/-71 ... +463/-156 before reaching 450/150.
static const int AXIS_FHT7901_REC[] = {
    530, -71, 531, -93, 515, -106, 503, -116, 495, -124, 486, -132, 479, -140, 473, -144,
    468, -149, 463, -156, 134, -492, 447, -154, 138, -488, 449, -153, 138, -488, 450, -151,
    141, -486, 451, -153, 137, -489, 126, -482, 137, -474, 463, -142, 148, -480, 134, -477,
    141, -4737, 530, -73, 530, -93, 514, -106, 504, -114, 496, -124, 487, -133, 478, -139,
    474, -144, 468, -149, 464, -155, 134, -492, 447, -154, 138, -489, 448, -152, 141, -485,
    450, -153, 139, -489, 449, -152, 138, -489, 125, -485, 133, -478, 461, -143, 148, -478,
    135, -476, 141, -4738, 530, -73, 531, -92, 515, -105, 503, -117, 494, -126, 485, -133,
    478, -139, 473, -146, 466, -151, 462, -155, 135, -491, 448, -153, 138, -490, 448, -155,
    135, -489, 450, -151, 141, -487, 450, -151, 140, -487, 126, -484, 134, -477, 461, -142,
    150, -478, 135, -476, 141, -4739, 529, -71, 532, -92, 516, -105, 503, -116, 495, -124,
    487, -132, 480, -138, 473, -147, 465, -150, 463, -154, 137, -490, 448, -154, 137, -489,
    448, -154, 137, -489, 450, -152, 139, -488, 449, -152, 141, -486, 125, -485, 135, -476,
    461, -142, 149, -480, 133, -476, 142, -4738, 530, -72, 531, -92, 516, -104, 504, -116,
    494, -126, 485, -133, 479, -139, 472, -147, 466, -151, 461, -157, 133, -493, 446, -154,
    139, -488, 449, -152, 139, -488, 450, -152, 139, -487, 451, -151, 139, -488, 125, -485,
    134, -477, 461, -144, 147, -480, 133, -478, 139, -4740, 528, -73, 532, -92, 514, -106,
    504, -115, 495, -124, 488, -130, 481, -139, 473, -143, 468, -151, 461, -160, 131, -492,
    447, -153, 139, -487, 453, -150, 138, -488, 449, -153, 138, -488, 451, -150, 142, -487,
    125, -484, 134, -478, 460, -141, 154, -475, 137, -474, 143, -4735, 532, -71, 532, -92,
    514, -106, 504, -117, 492, -126, 486, -132, 479, -139, 473, -151, 462, -150, 461, -156,
    135, -492, 446, -155, 137, -490, 448, -153, 138, -488, 449, -154, 137, -488, 451, -152,
    139, -488, 124, -487, 131, -479, 460, -143, 149, -478, 135, -476, 141, -4738, 530, -73,
    530, -93, 514, -107, 503, -115, 495, -126, 484, -133, 479, -139, 473, -144, 469, -149,
    463, -154, 138, -489, 448, -154, 137, -490, 448, -153, 137, -490, 449, -153, 138, -488,
    450, -152, 139, -487, 127, -483, 135, -477, 461, -143, 147, -480, 134, -477, 140, -4738,
};

static int failures = 0;

static void check(const char* name, bool cond, const char* detail = "") {
  std::printf("%-46s %s %s\n", name, cond ? "PASS" : "FAIL", detail);
  if (!cond) failures++;
}

// Decode a quantized FixedCode back to a 12-symbol PT2262 code so we can
// verify capture reproduced the original bits.
static bool decodePt(const FixedCode& fc, uint32_t& code) {
  // Drop the trailing sync gap, then read pairs.
  int count = fc.count;
  if (count < 2) return false;
  // Expect first pulse high.
  if (!(fc.flags & 1)) return false;
  // Last pulse should be the long gap; ignore it and the sync-high before it.
  int dataPulses = count - 2;  // minus [sync high][sync gap]
  if (dataPulses != 48) return false;
  code = 0;
  for (int sym = 0; sym < 12; sym++) {
    // Each symbol: 2 pairs of (high,low). Read first pair to get the bit.
    int hi = fc.units[sym * 4 + 0];
    int lo = fc.units[sym * 4 + 1];
    int bit;
    if (hi >= 2 && lo == 1) bit = 1;
    else if (hi == 1 && lo >= 2) bit = 0;
    else return false;
    code = (code << 1) | bit;
  }
  return true;
}

int main() {
  const uint32_t CODE = 0b101100110101;  // arbitrary 12-bit "Cuppon" code
  const char* err = nullptr;

  {
    std::vector<FcPulse> v;
    Opts o;
    for (int i = 0; i < 6; i++) pt2262Frame(v, CODE, o);
    FixedCode fc{};
    bool ok = fc_analyze(v.data(), v.size(), fc, &err);
    uint32_t got = 0;
    ok = ok && decodePt(fc, got) && got == CODE;
    char d[64];
    std::snprintf(d, sizeof(d), "(base=%u count=%u got=%03X)", fc.base_us, fc.count, got);
    check("clean PT2262, base 350", ok, d);
  }
  {
    std::vector<FcPulse> v;
    Opts o;
    o.skew = 90;
    for (int i = 0; i < 6; i++) pt2262Frame(v, CODE, o);
    FixedCode fc{};
    uint32_t got = 0;
    bool ok = fc_analyze(v.data(), v.size(), fc, &err) && decodePt(fc, got) && got == CODE;
    char d[64];
    std::snprintf(d, sizeof(d), "(base=%u err=%s)", fc.base_us, err ? err : "-");
    check("highs stretched +90us", ok, d);
  }
  {
    std::vector<FcPulse> v;
    Opts o;
    o.base = 450;
    o.jitter = 60;
    o.skew = -70;
    for (int i = 0; i < 8; i++) pt2262Frame(v, CODE, o);
    FixedCode fc{};
    uint32_t got = 0;
    bool ok = fc_analyze(v.data(), v.size(), fc, &err) && decodePt(fc, got) && got == CODE;
    char d[80];
    std::snprintf(d, sizeof(d), "(base=%u count=%u got=%03X want=%03X)", fc.base_us, fc.count,
                  got, CODE);
    check("base 450, jitter+-60, skew-70", ok, d);
  }
  {
    std::vector<FcPulse> v;
    Opts o;
    o.jitter = 40;
    noise(v, 40);
    for (int i = 0; i < 6; i++) pt2262Frame(v, CODE, o);
    noise(v, 40);
    FixedCode fc{};
    uint32_t got = 0;
    bool ok = fc_analyze(v.data(), v.size(), fc, &err) && decodePt(fc, got) && got == CODE;
    check("frames surrounded by noise", ok);
  }
  {
    std::vector<FcPulse> v;
    noise(v, 400);
    FixedCode fc{};
    bool ok = fc_analyze(v.data(), v.size(), fc, &err);
    check("pure noise is rejected", !ok, err ? err : "");
  }
  {
    std::vector<FcPulse> v;
    Opts o;
    pt2262Frame(v, CODE, o);  // only one frame, no repeat
    FixedCode fc{};
    bool ok = fc_analyze(v.data(), v.size(), fc, &err);
    check("single frame (no repeat) rejected", !ok, err ? err : "");
  }

  // ---- EV1527 / HS1527: 24 bits, "0" = 1 high + 3 low, "1" = 3 high + 1 low,
  // sync = 1 high + 31 low. The most common chip in generic fixed-code remotes.
  auto ev1527 = [](std::vector<FcPulse>& v, uint32_t code, const Opts& o) {
    for (int i = 23; i >= 0; i--) {
      if ((code >> i) & 1) {
        push(v, true, 3 * o.base, o);
        push(v, false, o.base, o);
      } else {
        push(v, true, o.base, o);
        push(v, false, 3 * o.base, o);
      }
    }
    push(v, true, o.base, o);
    push(v, false, 31 * o.base, o);
  };
  const uint32_t EV = 0xC5A39E;  // 20-bit address + 4-bit key
  {
    std::vector<FcPulse> v;
    Opts o;
    o.base = 320;
    o.skew = 80;
    o.jitter = 50;
    noise(v, 600);
    for (int i = 0; i < 10; i++) ev1527(v, EV, o);
    noise(v, 600);
    FixedCode fc{};
    FcResult r{};
    uint32_t bits = 0;
    bool ok = fc_analyze(v.data(), v.size(), fc, &err, &r);
    const int nb = ok ? fc_guess_bits(fc, bits) : -1;
    char d[96];
    std::snprintf(d, sizeof(d), "(base=%u frames=%d skew=%d bits=%d code=%06X)", fc.base_us,
                  r.frames, r.skew, nb, bits);
    check("EV1527 in noise, skew+80 jitter+-50", ok && nb == 24 && bits == EV, d);
  }
  {
    // Receiver noise leaking into some sync gaps breaks those frames; the
    // remaining clean repeats must still win.
    std::vector<FcPulse> v;
    Opts o;
    o.skew = 60;
    for (int i = 0; i < 10; i++) {
      ev1527(v, EV, o);
      if (i % 3 == 1) {  // split the gap with junk
        v.back().us = 3000;
        noise(v, 7);
        v.push_back({false, 6000});
      }
    }
    FixedCode fc{};
    FcResult r{};
    uint32_t bits = 0;
    bool ok = fc_analyze(v.data(), v.size(), fc, &err, &r) && fc_guess_bits(fc, bits) == 24 &&
              bits == EV;
    char d[48];
    std::snprintf(d, sizeof(d), "(frames=%d)", r.frames);
    check("noise inside some gaps", ok, d);
  }
  {
    // Round trip: capture -> expand (what the transmitter sends) -> through a
    // skewed receiver again -> capture -> identical code.
    std::vector<FcPulse> v;
    Opts o;
    o.skew = 100;
    o.jitter = 40;
    for (int i = 0; i < 6; i++) ev1527(v, EV, o);
    FixedCode a{}, b{};
    bool ok = fc_analyze(v.data(), v.size(), a, &err);
    std::vector<FcPulse> tx(FC_MAX_PULSES), rx;
    const int m = fc_expand(a, tx.data(), FC_MAX_PULSES);
    Opts o2;
    o2.skew = -60;
    o2.jitter = 40;
    for (int rep = 0; rep < 6; rep++)
      for (int k = 0; k < m; k++) push(rx, tx[k].high, tx[k].us, o2);
    ok = ok && fc_analyze(rx.data(), rx.size(), b, &err);
    ok = ok && a.count == b.count && std::memcmp(a.units, b.units, a.count - 1) == 0;
    check("capture -> replay -> recapture identical", ok);
  }
  {
    // Just two repeats is the minimum we accept.
    std::vector<FcPulse> v;
    Opts o;
    ev1527(v, EV, o);
    ev1527(v, EV, o);
    FixedCode fc{};
    uint32_t bits = 0;
    bool ok = fc_analyze(v.data(), v.size(), fc, &err) && fc_guess_bits(fc, bits) == 24 &&
              bits == EV;
    check("two repeats are enough", ok);
  }
  {
    // Two different remotes in one capture: the one held longer wins.
    std::vector<FcPulse> v;
    Opts o;
    for (int i = 0; i < 3; i++) ev1527(v, 0x111111, o);
    for (int i = 0; i < 7; i++) ev1527(v, EV, o);
    FixedCode fc{};
    uint32_t bits = 0;
    bool ok = fc_analyze(v.data(), v.size(), fc, &err) && fc_guess_bits(fc, bits) == 24 &&
              bits == EV;
    check("majority frame wins over another remote", ok);
  }
  {
    // What the sketch actually records: a long stretch of idle receiver noise
    // before the user presses, then the held remote (fills a 1500-pulse buffer).
    std::vector<FcPulse> v;
    Opts o;
    o.base = 300;
    o.skew = 70;
    o.jitter = 45;
    noise(v, 1100);
    for (int i = 0; i < 8; i++) ev1527(v, EV, o);
    FixedCode fc{};
    FcResult r{};
    uint32_t bits = 0;
    bool ok = fc_analyze(v.data(), v.size(), fc, &err, &r) && fc_guess_bits(fc, bits) == 24 &&
              bits == EV;
    char d[64];
    std::snprintf(d, sizeof(d), "(%zu pulses, frames=%d)", v.size(), r.frames);
    check("1100 noise pulses then 8 frames", ok, d);
  }
  {
    // How many repeats survive the per-frame fit at increasing jitter.
    for (int j : {30, 60, 90}) {
      std::vector<FcPulse> v;
      Opts o;
      o.base = 320;
      o.skew = 80;
      o.jitter = j;
      for (int i = 0; i < 20; i++) ev1527(v, EV, o);
      FixedCode fc{};
      FcResult r{};
      uint32_t bits = 0;
      bool ok = fc_analyze(v.data(), v.size(), fc, &err, &r) && fc_guess_bits(fc, bits) == 24 &&
                bits == EV;
      char name[64], d[48];
      std::snprintf(name, sizeof(name), "20 frames, jitter +-%d us (%.0f%% of base)", j,
                    100.0 * j / o.base);
      std::snprintf(d, sizeof(d), "(%d/20 frames kept)", r.frames);
      check(name, ok, d);
    }
  }
  {
    // 1:2 ratio code (CAME / Nice Flo style): start pulse, 12 bits, long gap.
    // Replay is protocol-agnostic, so a capture -> expand -> recapture round
    // trip must reproduce it exactly even though fc_guess_bits can't name it.
    auto came = [](std::vector<FcPulse>& v, uint32_t code, const Opts& o) {
      push(v, true, o.base, o);  // start bit
      for (int i = 11; i >= 0; i--) {
        if ((code >> i) & 1) {
          push(v, false, o.base, o);
          push(v, true, 2 * o.base, o);
        } else {
          push(v, false, 2 * o.base, o);
          push(v, true, o.base, o);
        }
      }
      push(v, false, 36 * o.base, o);
    };
    std::vector<FcPulse> v;
    Opts o;
    o.base = 320;
    o.skew = 70;
    o.jitter = 50;
    for (int i = 0; i < 8; i++) came(v, 0xA5C, o);
    FixedCode a{}, b{};
    FcResult r{};
    bool ok = fc_analyze(v.data(), v.size(), a, &err, &r);
    std::vector<FcPulse> tx(FC_MAX_PULSES), rx;
    const int m = ok ? fc_expand(a, tx.data(), FC_MAX_PULSES) : 0;
    for (int rep = 0; rep < 6; rep++)
      for (int k = 0; k < m; k++) push(rx, tx[k].high, tx[k].us, o);
    ok = ok && fc_analyze(rx.data(), rx.size(), b, &err);
    ok = ok && a.count == b.count && std::memcmp(a.units, b.units, a.count - 1) == 0;
    // Each pulse must be 1 or 2 units, and the gap long.
    for (int k = 0; ok && k + 1 < a.count; k++) ok = a.units[k] == 1 || a.units[k] == 2;
    char d[64];
    std::snprintf(d, sizeof(d), "(base=%u count=%u frames=%d)", a.base_us, a.count, r.frames);
    check("1:2 ratio code (CAME style) round trip", ok, d);
  }
  {
    // HT6P20-style low-first frame: sync high 1, 24 bits as (low, high) with
    // short-first = 0, then a 23-unit gap. Common in Turkish shutter remotes.
    auto ht6p20 = [](std::vector<FcPulse>& v, uint32_t code, const Opts& o) {
      push(v, true, o.base, o);
      for (int i = 23; i >= 0; i--) {
        const bool one = (code >> i) & 1;
        push(v, false, (one ? 2 : 1) * o.base, o);
        push(v, true, (one ? 1 : 2) * o.base, o);
      }
      push(v, false, 23 * o.base, o);
    };
    const uint32_t HT = 0x3C5A96;
    std::vector<FcPulse> v;
    Opts o;
    o.base = 260;
    o.skew = -20;
    o.jitter = 40;
    noise(v, 300);
    for (int i = 0; i < 8; i++) ht6p20(v, HT, o);
    FixedCode fc{};
    FcResult r{};
    uint32_t bits = 0;
    FcStyle st = FC_STYLE_UNKNOWN;
    bool ok = fc_analyze(v.data(), v.size(), fc, &err, &r);
    const int nb = ok ? fc_guess_bits(fc, bits, &st) : -1;
    char d[96];
    std::snprintf(d, sizeof(d), "(base=%u count=%u frames=%d bits=%d code=%06X style=%d)",
                  fc.base_us, fc.count, r.frames, nb, bits, (int)st);
    check("HT6P20-style low-first frame decoded", ok && nb == 24 && bits == HT &&
          st == FC_STYLE_LOW_FIRST, d);

    // Loopback comparison: transmit the stored code through a different
    // receiver skew and check fc_same_code agrees.
    std::vector<FcPulse> tx(FC_MAX_PULSES), rx;
    const int m = fc_expand(fc, tx.data(), FC_MAX_PULSES);
    Opts o2;
    o2.skew = 50;
    o2.jitter = 40;
    for (int rep = 0; rep < 10; rep++)
      for (int k = 0; k < m; k++) push(rx, tx[k].high, tx[k].us, o2);
    FixedCode back{};
    ok = fc_analyze(rx.data(), rx.size(), back, &err) && fc_same_code(fc, back);
    check("fc_same_code: loopback of HT6P20 frame", ok);

    FixedCode other = fc;
    other.units[5] = other.units[5] == 1 ? 2 : 1;  // flip one bit
    check("fc_same_code: one flipped bit differs", !fc_same_code(fc, other));
    other = fc;
    other.base_us = (uint16_t)(fc.base_us * 13 / 10);
    check("fc_same_code: 30% slower base differs", !fc_same_code(fc, other));
  }
  {
    // EV1527 must still be reported as high-first.
    std::vector<FcPulse> v;
    Opts o;
    for (int i = 0; i < 4; i++) ev1527(v, EV, o);
    FixedCode fc{};
    uint32_t bits = 0;
    FcStyle st = FC_STYLE_UNKNOWN;
    bool ok = fc_analyze(v.data(), v.size(), fc, &err) && fc_guess_bits(fc, bits, &st) == 24 &&
              bits == EV && st == FC_STYLE_HIGH_FIRST;
    check("EV1527 reported as high-first", ok);
  }
  {
    // Regression: the real Axis dump above. Every frame starts with ~10 bits
    // distorted by slicer settling; pair sums keep them decodable.
    std::vector<FcPulse> v;
    for (int x : AXIS_FHT7901_REC) v.push_back({x > 0, (uint16_t)(x > 0 ? x : -x)});
    FixedCode fc{};
    FcResult r{};
    uint32_t bits = 0;
    bool ok = fc_analyze(v.data(), v.size(), fc, &err, &r) && fc_guess_bits(fc, bits) == 24 &&
              bits == 0xFFD544 && fc.base_us > 140 && fc.base_us < 170 && fc.units[0] == 3 &&
              fc.units[1] == 1 && fc.units[fc.count - 2] == 1;
    char d[96];
    std::snprintf(d, sizeof(d), "(base=%u frames=%d code=%06X gap=%u)", fc.base_us, r.frames, bits,
                  fc.units[fc.count - 1]);
    check("real Axis FHT-7901 dump (slicer ramp)", ok, d);
  }
  {
    // Synthetic slicer ramp: after each long gap the high->low edge comes
    // late by 85 us, decaying over ~10 bits (as seen in the real dump), on
    // top of skew and jitter. At 150 us and 320 us bases.
    for (int base : {150, 320}) {
      std::vector<FcPulse> v;
      Opts o;
      o.base = base;
      o.skew = 10;
      o.jitter = 30;
      for (int f = 0; f < 8; f++) {
        int ramp = 85;
        for (int i = 23; i >= 0; i--) {
          const bool one = (EV >> i) & 1;
          push(v, true, (one ? 3 : 1) * base + ramp, o);
          push(v, false, (one ? 1 : 3) * base - ramp, o);
          ramp = ramp * 3 / 4;
        }
        push(v, true, base, o);
        push(v, false, 31 * base, o);
      }
      FixedCode fc{};
      FcResult r{};
      uint32_t bits = 0;
      bool ok = fc_analyze(v.data(), v.size(), fc, &err, &r) && fc_guess_bits(fc, bits) == 24 &&
                bits == EV;
      char name[64], d[64];
      std::snprintf(name, sizeof(name), "slicer ramp 85us, EV1527 base %d", base);
      std::snprintf(d, sizeof(d), "(base=%u frames=%d)", fc.base_us, r.frames);
      check(name, ok, d);
    }
  }
  {
    int falsePos = 0;
    for (int t = 0; t < 200; t++) {
      std::vector<FcPulse> v;
      noise(v, 1500);
      FixedCode fc{};
      if (fc_analyze(v.data(), v.size(), fc, &err)) falsePos++;
    }
    char d[48];
    std::snprintf(d, sizeof(d), "(%d/200 accepted)", falsePos);
    check("200 noise captures: no false codes", falsePos == 0, d);
  }

  std::printf("\n%s\n", failures ? "SOME TESTS FAILED" : "ALL TESTS PASSED");
  return failures ? 1 : 0;
}
