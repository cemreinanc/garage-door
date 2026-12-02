// KeeLoq OOK/PWM frame decoder (Nice Smilo, HCS200/300/301 and similar).
//
// Plain C++ with no Arduino dependencies, so the same file builds into the
// sketch and into the host-side test in firmware/test/.
//
// Timing reference: Flipper Zero firmware, lib/subghz/protocols/keeloq.c
//   TE = 400 us (some remotes use 200 us; TE is measured from the preamble)
//   preamble : ~11-12 x (high TE, low TE)
//   header   : low 10 x TE
//   bit "1"  : high TE,   low 2xTE
//   bit "0"  : high 2xTE, low TE
//   64 data bits LSB-first (32-bit encrypted hop, then 28-bit serial + 4-bit
//   button), then 1-2 status bits, then a long guard gap.
//
// The "fixed" 32 bits (serial + button) are sent in clear text and are the
// same on every press. They are all this project needs to recognise a remote;
// the encrypted hop is not decrypted here.
#pragma once
#include <stdint.h>

struct KeeloqFrame {
  uint32_t fix;   // button << 28 | serial (clear text, constant per key)
  uint32_t hop;   // encrypted rolling part (changes every press)
  uint16_t te;    // measured base pulse length, microseconds
  int16_t skew;   // receiver stretch of high pulses, microseconds
  uint8_t bits;   // bits seen before the guard gap (64..66 normally)

  uint32_t serial() const { return fix & 0x0FFFFFFFu; }
  uint8_t button() const { return (uint8_t)(fix >> 28); }
};

class KeeloqDecoder {
 public:
  // Feed one pulse: `high` is the level of the pulse that just ended and
  // `us` its duration. Returns true when `out` holds a complete frame.
  bool feed(bool high, uint32_t us, KeeloqFrame& out) {
    switch (state_) {
      case kReset:
        startPreambleIf(high, us);
        return false;

      case kPreamble: {
        const uint32_t est = (hiSum_ + loSum_) / (hiN_ + loN_);
        // Compare against earlier pulses of the same level: receiver skew
        // makes preamble highs and lows differ from each other, not from
        // themselves. The first low only gets a loose check against the highs.
        const uint32_t n = high ? hiN_ : loN_;
        const uint32_t ref = n ? (high ? hiSum_ : loSum_) / n : est;
        if (within(us, ref, n ? 35 : 75)) {
          addPreamble(high, us);
          return false;
        }
        // Header: a low of ~10 TE after enough preamble pulses.
        if (!high && hiN_ >= 3 && loN_ >= 3 && us > 7 * est && us < 14 * est) {
          te_ = (int32_t)est;
          skew_ = ((int32_t)(hiSum_ / hiN_) - (int32_t)(loSum_ / loN_)) / 2;
          data_ = 0;
          nbits_ = 0;
          state_ = kBitHigh;
          return false;
        }
        startPreambleIf(high, us);
        return false;
      }

      case kBitHigh:
        if (high && (int32_t)us < 4 * te_) {
          lastHigh_ = (int32_t)us - skew_;
          state_ = kBitLow;
        } else {
          failed();
          startPreambleIf(high, us);
        }
        return false;

      case kBitLow: {
        if (high) {  // two highs in a row: lost an edge, resync
          failed();
          startPreambleIf(high, us);
          return false;
        }
        const int32_t low = (int32_t)us + skew_;
        if (low > 3 * te_) {
          // Guard gap. The last bit's low half merged into it, so its value
          // comes from the high half alone (short high = 1).
          pushBit(lastHigh_ * 2 < 3 * te_);
          state_ = kReset;
          if (nbits_ >= 64 && nbits_ <= 68) {
            out.fix = (uint32_t)(data_ >> 32);
            out.hop = (uint32_t)(data_ & 0xFFFFFFFFu);
            out.te = (uint16_t)te_;
            out.skew = (int16_t)skew_;
            out.bits = nbits_;
            return true;
          }
          lastBits_ = nbits_;
          failures_++;
          return false;
        }
        // Normal bit: high + low ~ 3 TE, and one half clearly longer.
        const int32_t total = lastHigh_ + low;
        const int32_t diff = lastHigh_ > low ? lastHigh_ - low : low - lastHigh_;
        if (total * 10 < 22 * te_ || total * 10 > 38 * te_ || diff * 10 < 4 * te_) {
          failed();
          return false;
        }
        pushBit(lastHigh_ < low);
        state_ = kBitHigh;
        return false;
      }
    }
    return false;
  }

  // Bit count of the most recent frame that started but did not complete.
  // Useful when tuning: 0 means no header is seen at all.
  uint8_t lastFailedBits() const { return lastBits_; }
  // Frames that got past the header but did not complete.
  uint32_t failures() const { return failures_; }

 private:
  enum State : uint8_t { kReset, kPreamble, kBitHigh, kBitLow };

  static bool within(uint32_t v, uint32_t target, uint32_t pct) {
    const uint32_t d = v > target ? v - target : target - v;
    return d * 100 <= target * pct;
  }

  void addPreamble(bool high, uint32_t us) {
    if (hiN_ + loN_ >= 48) return;  // enough samples
    if (high) {
      hiSum_ += us;
      hiN_++;
    } else {
      loSum_ += us;
      loN_++;
    }
  }

  void startPreambleIf(bool high, uint32_t us) {
    hiSum_ = loSum_ = hiN_ = loN_ = 0;
    if (high && us >= 120 && us <= 800) {
      addPreamble(true, us);
      state_ = kPreamble;
    } else {
      state_ = kReset;
    }
  }

  void failed() {
    lastBits_ = nbits_;
    failures_++;
    state_ = kReset;
  }

  // Bits arrive LSB-first: the first bit received is bit 0 of the hop.
  void pushBit(bool one) {
    if (nbits_ < 64 && one) data_ |= (uint64_t)1 << nbits_;
    if (nbits_ < 255) nbits_++;
  }

  State state_ = kReset;
  uint32_t hiSum_ = 0, loSum_ = 0, hiN_ = 0, loN_ = 0;
  int32_t te_ = 400;
  int32_t skew_ = 0;
  int32_t lastHigh_ = 0;
  uint64_t data_ = 0;
  uint8_t nbits_ = 0;
  uint8_t lastBits_ = 0;
  uint32_t failures_ = 0;
};
