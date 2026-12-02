// Fixed-code (OOK) capture and replay for simple 433 MHz remotes such as the
// Cuppon SN-32 NV ("Fix Code"). Protocol-agnostic: it records the raw pulse
// train of a held remote, finds the frame that repeats, and stores it as
// integer multiples of a base time unit. Replaying those units regenerates a
// clean signal without the receiver's duty-cycle skew and jitter.
//
// This works for the Cuppon and other PT2262 / EV1527 / HT6P20-style remotes
// because a fixed code sends the SAME frame on every press. Rolling codes such
// as Nice Smilo cannot be replayed this way; keeloq_decoder.h handles those.
//
// No Arduino dependencies, so the same logic builds into the sketch and into
// firmware/test/.
#pragma once
#include <stdint.h>

#ifndef FC_MAX_PULSES
#define FC_MAX_PULSES 200  // pulses in one stored frame (fixed codes are < ~130)
#endif

// One captured frame, ready to replay. Pulses strictly alternate level,
// starting high when (flags & 1). Pulse i lasts units[i] * base_us. The last
// pulse is the long inter-frame gap (a low), so sending the frame repeatedly
// reproduces the remote's spacing between repeats.
struct FixedCode {
  uint16_t base_us;              // base time unit, microseconds
  uint8_t count;                 // number of pulses used
  uint8_t flags;                 // bit0: first pulse is high
  uint8_t units[FC_MAX_PULSES];  // width of each pulse in base units (1..255)
};

struct FcPulse {
  bool high;    // level of this pulse
  uint16_t us;  // duration, microseconds
};

struct FcResult {
  int frames;   // identical frames found (2+ means a solid capture)
  int16_t skew; // receiver stretch of highs, microseconds (for info)
};

namespace fc_detail {

constexpr int kMaxFrames = 12;  // frames fitted per threshold (plenty to vote)
constexpr int kMinFrameLen = 8;

inline int roundPos(float x) {
  const int v = (int)(x + 0.5f);
  return v < 1 ? 1 : v;
}

inline float absf(float x) { return x < 0 ? -x : x; }

// Pair-sum base refinement and skew estimate, starting from `base`.
// Returns how many pair halves land within 0.2 unit of a whole number:
// the right base makes most individual pulses fit, a wrong multiple doesn't.
inline int refineBase(const FcPulse* p, int npairs, float& base, float& skew) {
  // 1. Base from pair sums (skew and slicer drift cancel in a sum).
  for (int it = 0; it < 4; it++) {
    double sw = 0;
    int su = 0;
    for (int k = 0; k < npairs; k++) {
      const float s = (float)p[2 * k].us + p[2 * k + 1].us;
      int S = roundPos(s / base);
      if (S < 2) S = 2;
      sw += s;
      su += S;
    }
    base = (float)(sw / su);
    if (base < 60) return -1;
  }
  // 2. Skew: average stretch of highs over lows, given the current split.
  skew = 0;
  for (int it = 0; it < 3; it++) {
    double acc = 0;
    for (int k = 0; k < npairs; k++) {
      const float hi = p[2 * k].us, lo = p[2 * k + 1].us;
      int S = roundPos((hi + lo) / base);
      if (S < 2) S = 2;
      int h = roundPos((hi - skew) / base);
      if (h > S - 1) h = S - 1;
      acc += ((hi - h * base) - (lo - (S - h) * base)) / 2;
    }
    skew = (float)(acc / npairs);
  }
  int good = 0;
  for (int k = 0; k < npairs; k++) {
    const float hf = (p[2 * k].us - skew) / base, lf = (p[2 * k + 1].us + skew) / base;
    good += absf(hf - roundPos(hf)) <= 0.2f;
    good += absf(lf - roundPos(lf)) <= 0.2f;
  }
  return good;
}

// Fit base time and receiver skew to one frame and quantize it into units.
//
// Works on (high, low) PAIRS. A superhet receiver's data slicer moves the edge
// *between* a high and the following low (constant skew, plus a ramp of up to
// ~80 us for the first ~10 bits after each long gap while it settles), but the
// pair's total length is preserved. So:
//   1. base comes from the pair sums alone (skew and slicer drift cancel),
//   2. each pair's total is rounded to whole units,
//   3. the split inside the pair is rounded after removing the average skew,
//      and clamped so each half is at least 1 unit.
// Pair sums alone can't tell 4 x 154 us from 5 x 123 us, so the nearby unit
// counts are all tried and the one where most single pulses fit wins.
// The frame is p[0..len-1]: p[0] is high, levels alternate, and the last pulse
// is the gap (a low), so len is even and p[len-2] is a lone high (the
// sync/stop pulse) that is quantized on its own.
// Returns false if the frame isn't a clean multiple-of-base code.
inline bool fitFrame(const FcPulse* p, int len, uint8_t* units, float& base, float& skew) {
  if (len < 4 || (len & 1) || !p[0].high) return false;
  const int npairs = (len - 2) / 2;
  const int lone = len - 2;

  // Seed: in nearly every fixed code the shorter half of a pair is about 1
  // unit (1:2, 1:3, 1:1 ...), and the median ignores pairs distorted by
  // slicer settling. Same for the pair sums.
  float shorter[FC_MAX_PULSES / 2], sums[FC_MAX_PULSES / 2];
  for (int k = 0; k < npairs; k++) {
    const float hi = p[2 * k].us, lo = p[2 * k + 1].us;
    const float v = hi < lo ? hi : lo, s = hi + lo;
    int j = k;  // insertion sorts, npairs <= 100
    while (j > 0 && shorter[j - 1] > v) { shorter[j] = shorter[j - 1]; j--; }
    shorter[j] = v;
    j = k;
    while (j > 0 && sums[j - 1] > s) { sums[j] = sums[j - 1]; j--; }
    sums[j] = s;
  }
  const float seed = shorter[npairs / 2], msum = sums[npairs / 2];
  if (seed < 50) return false;
  int s0 = roundPos(msum / seed);
  if (s0 < 2) s0 = 2;

  int bestGood = -1;
  for (int S = s0 - 1; S <= s0 + 1; S++) {
    if (S < 2) continue;
    float b = msum / S, s = 0;
    const int good = refineBase(p, npairs, b, s);
    if (good > bestGood) {  // ties keep the smaller unit count (bigger base)
      bestGood = good;
      base = b;
      skew = s;
    }
  }
  if (bestGood < 0 || base < 60) return false;

  // 3. Quantize and check how well the units explain the pulses.
  float worstSum = 0, worstSplit = 0;
  for (int k = 0; k < npairs; k++) {
    const float hi = p[2 * k].us, lo = p[2 * k + 1].us;
    const float sf = (hi + lo) / base;
    int S = roundPos(sf);
    if (S < 2) S = 2;
    const float hf = (hi - skew) / base;
    int h = roundPos(hf);
    if (h > S - 1) h = S - 1;
    const int l = S - h;
    if (h > 8 || l > 8) return false;  // data pulses are small multiples
    units[2 * k] = (uint8_t)h;
    units[2 * k + 1] = (uint8_t)l;
    const float rs = absf(sf - S), rh = absf(hf - h);
    if (rs > worstSum) worstSum = rs;
    if (rh > worstSplit) worstSplit = rh;
  }
  const float lf = (p[lone].us - skew) / base;
  const int lu = roundPos(lf);
  if (lu > 8 || absf(lf - lu) > 0.45f) return false;
  units[lone] = (uint8_t)lu;
  int gu = roundPos((p[len - 1].us + skew) / base);
  if (gu > 255) gu = 255;
  if (gu < 6) return false;  // the gap must be clearly longer than any data pulse
  units[len - 1] = (uint8_t)gu;

  // Pair totals must be whole units: noise, or a capture cut in the wrong
  // place, fails here. The split may be off by more (slicer settling) and is
  // fixed by the clamp. Anything that slips through still has to repeat
  // identically across frames to be accepted.
  return worstSum <= 0.35f && worstSplit <= 0.6f;
}

inline bool sameFrame(const uint8_t* a, const uint8_t* b, int len) {
  for (int k = 0; k < len - 1; k++)
    if (a[k] != b[k]) return false;
  // Gaps vary between repeats; accept within ~25%.
  const int ga = a[len - 1], gb = b[len - 1];
  const int d = ga > gb ? ga - gb : gb - ga;
  return d * 4 <= (ga > gb ? ga : gb);
}

}  // namespace fc_detail

// Analyze a raw recording of a held fixed-code remote. On success fills `out`
// and returns true; `res` (optional) reports how many identical frames
// backed the result. On failure `*err` (optional) says why.
inline bool fc_analyze(const FcPulse* p, uint16_t n, FixedCode& out, const char** err,
                       FcResult* res = nullptr) {
  using namespace fc_detail;
  if (err) *err = "no repeating frame found (hold the remote closer, longer)";
  if (n < 2 * kMinFrameLen) {
    if (err) *err = "too few pulses (press and hold the remote)";
    return false;
  }

  static uint8_t cand[kMaxFrames][FC_MAX_PULSES];
  static float candBase[kMaxFrames];
  static float candSkew[kMaxFrames];
  int bestScore = 0, bestFrames = 0, bestLen = 0;
  int16_t bestSkew = 0;

  // Gap threshold candidates, ascending. A frame is the run of pulses up to
  // and including a low longer than the threshold.
  static uint16_t lenCount[FC_MAX_PULSES + 1];
  uint32_t lastSig = 0;
  for (uint32_t thr = 1500; thr <= 24000; thr = thr * 5 / 4) {
    // A frame is the run of pulses after one gap, up to and including the
    // next. The recording's start counts as a boundary; junk before the
    // first real gap fails the fit below.
    // Pass 1: histogram of frame lengths (frames must start on a high).
    for (int l = 0; l <= FC_MAX_PULSES; l++) lenCount[l] = 0;
    int prev = -1;
    uint32_t sig = 2166136261u;  // FNV-1a over the boundary positions
    for (int i = 0; i < n; i++) {
      if (p[i].high || p[i].us <= thr) continue;
      const int len = i - prev;
      if (len >= kMinFrameLen && len <= FC_MAX_PULSES && p[prev + 1].high) lenCount[len]++;
      sig = (sig ^ (uint32_t)i) * 16777619u;
      prev = i;
    }
    // Neighbouring thresholds usually split at exactly the same gaps; the
    // result would be identical, so skip the costly fitting (soft-float on
    // the ESP8266).
    if (sig == lastSig) continue;
    lastSig = sig;
    // Most common length; ties go to the longer frame.
    int modeLen = 0, modeCnt = 0;
    for (int l = kMinFrameLen; l <= FC_MAX_PULSES; l++)
      if (lenCount[l] >= modeCnt && lenCount[l] > 0) {
        modeCnt = lenCount[l];
        modeLen = l;
      }
    if (modeCnt < 2) continue;

    // Pass 2: fit every frame of that length on its own.
    int nc = 0;
    prev = -1;
    for (int i = 0; i < n && nc < kMaxFrames; i++) {
      if (p[i].high || p[i].us <= thr) continue;
      const int len = i - prev;
      if (len == modeLen && p[prev + 1].high &&
          fitFrame(p + prev + 1, modeLen, cand[nc], candBase[nc], candSkew[nc]))
        nc++;
      prev = i;
    }
    if (nc < 2) continue;

    // Largest group of identical frames wins.
    int gBest = -1, gSize = 0;
    for (int a = 0; a < nc; a++) {
      int c = 0;
      for (int b = 0; b < nc; b++) c += sameFrame(cand[a], cand[b], modeLen);
      if (c > gSize) {
        gSize = c;
        gBest = a;
      }
    }
    if (gSize < 2) continue;

    // Prefer more agreeing frames, then longer frames (a threshold that is
    // too small splits one real frame into identical-looking pieces).
    const int score = gSize * modeLen;
    if (score < bestScore || (score == bestScore && modeLen <= bestLen)) continue;

    float bsum = 0, ssum = 0;
    for (int b = 0; b < nc; b++)
      if (sameFrame(cand[gBest], cand[b], modeLen)) {
        bsum += candBase[b];
        ssum += candSkew[b];
      }
    const float base = bsum / gSize;
    if (base < 60 || base > 5000) continue;

    bestScore = score;
    bestFrames = gSize;
    bestLen = modeLen;
    bestSkew = (int16_t)(ssum / gSize);
    out.base_us = (uint16_t)(base + 0.5f);
    out.count = (uint8_t)modeLen;
    out.flags = 1;  // frames are always taken starting on a high
    for (int k = 0; k < modeLen; k++) out.units[k] = cand[gBest][k];
  }

  if (!bestScore) return false;
  if (res) {
    res->frames = bestFrames;
    res->skew = bestSkew;
  }
  if (err) *err = nullptr;
  return true;
}

// Expand a stored code into the ideal pulse train for one frame (for tests
// and for transmitters that take a pulse list).
inline int fc_expand(const FixedCode& fc, FcPulse* outPulses, int max) {
  int n = 0;
  bool high = fc.flags & 1;
  for (int k = 0; k < fc.count && n < max; k++) {
    uint32_t us = (uint32_t)fc.units[k] * fc.base_us;
    if (us > 65535) us = 65535;
    outPulses[n++] = {high, (uint16_t)us};
    high = !high;
  }
  return n;
}

// Read n (short, long) / (long, short) pairs starting at units[first].
// Short-first = 0. Returns false if any pair isn't 1:2..1:4.
inline bool fc_read_pairs(const FixedCode& fc, int first, int n, uint32_t& bits) {
  bits = 0;
  for (int i = 0; i < n; i++) {
    const int a = fc.units[first + 2 * i], b = fc.units[first + 2 * i + 1];
    if (a == 1 && b >= 2 && b <= 4) bits = bits << 1;
    else if (b == 1 && a >= 2 && a <= 4) bits = (bits << 1) | 1;
    else return false;
  }
  return true;
}

enum FcStyle : uint8_t { FC_STYLE_UNKNOWN = 0, FC_STYLE_HIGH_FIRST, FC_STYLE_LOW_FIRST };

// Recognise the two common fixed-code layouts and return the bit count
// (bits MSB-first in `bits`), or -1:
//   high-first, EV1527 / PT2262:  [h l] x n, [sync high 1], [gap]
//   low-first,  HT6P20-style:     [sync high 1], [l h] x n, [gap]
// Informational only: replay never depends on knowing the protocol.
inline int fc_guess_bits(const FixedCode& fc, uint32_t& bits, FcStyle* style = nullptr) {
  if (style) *style = FC_STYLE_UNKNOWN;
  if (!(fc.flags & 1) || fc.count < 10 || (fc.count & 1)) return -1;
  const int pairs = (fc.count - 2) / 2;
  if (pairs > 32) return -1;
  if (fc.units[fc.count - 2] == 1 && fc_read_pairs(fc, 0, pairs, bits)) {
    if (style) *style = FC_STYLE_HIGH_FIRST;
    return pairs;
  }
  if (fc.units[0] == 1 && fc_read_pairs(fc, 1, pairs, bits)) {
    if (style) *style = FC_STYLE_LOW_FIRST;
    return pairs;
  }
  return -1;
}

// True if two captures describe the same signal: same pulse pattern, base
// within 12%, gap within 25%.
inline bool fc_same_code(const FixedCode& a, const FixedCode& b) {
  if (a.count != b.count || a.count < 2 || (a.flags & 1) != (b.flags & 1)) return false;
  const int db = (int)a.base_us - (int)b.base_us;
  if ((db < 0 ? -db : db) * 100 > (int)a.base_us * 12) return false;
  for (int k = 0; k < a.count - 1; k++)
    if (a.units[k] != b.units[k]) return false;
  const int ga = a.units[a.count - 1], gb = b.units[b.count - 1];
  const int dg = ga > gb ? ga - gb : gb - ga;
  return dg * 4 <= (ga > gb ? ga : gb);
}
