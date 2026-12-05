// Door position log in flash, so the position survives reboots and power cuts.
//
// Plain C++: the flash access comes in as three functions, so the same code
// runs on the ESP8266 (ESP.flashRead/Write/EraseSector) and in the host test
// in firmware/test/pos_log_test.cpp against a simulated NOR flash.
//
// Every save appends a 16-byte record to one of two 4 KB sectors; the newest
// valid record wins. When a sector is full, the other one is erased and used.
// So each sector is erased only every 512 saves, and a power cut can at worst
// spoil the record (or the erase) in progress: the previous record stays
// valid in the other sector or earlier in the same one.
#pragma once
#include <stddef.h>
#include <stdint.h>

struct PosFlash {
  bool (*read)(uint32_t addr, uint32_t* data, size_t len);
  bool (*write)(uint32_t addr, const uint32_t* data, size_t len);  // can only clear bits
  bool (*erase)(uint32_t sector);                                 // sector number (addr / 4096)
};

class PosLog {
 public:
  static constexpr uint32_t SECTOR = 4096;
  static constexpr uint8_t KNOWN = 1;   // the position is valid
  static constexpr uint8_t MOVING = 2;  // the motor was running

  // Use the two sectors at `base` (sector aligned). Reads the newest record
  // into pos / flags; returns false if there is none (or no room).
  bool begin(const PosFlash& flash, uint32_t base, uint32_t size, uint16_t& pos, uint8_t& flags) {
    f_ = flash;
    base_ = base;
    ok_ = size >= 2 * SECTOR && base % SECTOR == 0;
    if (!ok_) return false;
    bool found = false;
    Record r;
    for (uint8_t s = 0; s < 2; s++) {
      for (uint16_t i = 0; i < SLOTS; i++) {
        if (!f_.read(addr(s, i), r.words(), sizeof(r))) continue;
        if (!r.valid()) continue;
        if (found && (int32_t)(r.seq - seq_) <= 0) continue;
        found = true;
        seq_ = r.seq;
        sector_ = s;
        next_ = i + 1;
        pos = r.pos;
        flags = r.flags;
      }
    }
    if (!found) {
      sector_ = 0;
      next_ = SLOTS;  // the first save erases sector 1 and starts there
      return false;
    }
    // Saves go to the next blank slot (past a torn write, if there is one).
    for (; next_ < SLOTS; next_++) {
      if (f_.read(addr(sector_, next_), r.words(), sizeof(r)) && r.blank()) break;
    }
    lastPos_ = pos;
    lastFlags_ = flags;
    return true;
  }

  bool ok() const { return ok_; }

  // Append a record (skipped if it repeats the last one).
  bool save(uint16_t pos, uint8_t flags) {
    if (!ok_) return false;
    if (pos == lastPos_ && flags == lastFlags_) return true;
    Record r;
    r.magic = MAGIC;
    r.seq = seq_ + 1;
    r.pos = pos;
    r.flags = flags;
    r.pad = 0;
    r.hash = r.computeHash();
    if (next_ >= SLOTS) {
      const uint8_t other = sector_ ^ 1;
      if (!f_.erase(base_ / SECTOR + other)) return false;
      sector_ = other;
      next_ = 0;
    }
    const bool written = f_.write(addr(sector_, next_), r.words(), sizeof(r));
    next_++;  // a failed write may have left bits behind: never reuse the slot
    if (!written) return false;
    seq_ = r.seq;
    lastPos_ = pos;
    lastFlags_ = flags;
    return true;
  }

 private:
  static constexpr uint32_t MAGIC = 0x534F5044;  // "DPOS"

  struct alignas(4) Record {
    uint32_t magic;
    uint32_t seq;   // newer records have higher numbers
    uint16_t pos;
    uint8_t flags;
    uint8_t pad;
    uint32_t hash;  // of the 12 bytes above

    uint32_t* words() { return reinterpret_cast<uint32_t*>(this); }
    uint32_t computeHash() const {
      const uint8_t* p = reinterpret_cast<const uint8_t*>(this);
      uint32_t h = 2166136261u;  // FNV-1a
      for (int i = 0; i < 12; i++) h = (h ^ p[i]) * 16777619u;
      return h;
    }
    bool valid() const { return magic == MAGIC && hash == computeHash(); }
    bool blank() const {
      const uint32_t* w = reinterpret_cast<const uint32_t*>(this);
      return (w[0] & w[1] & w[2] & w[3]) == 0xFFFFFFFFu;
    }
  };
  static_assert(sizeof(Record) == 16, "record size");
  static constexpr uint16_t SLOTS = SECTOR / sizeof(Record);

  uint32_t addr(uint8_t sector, uint16_t slot) const { return base_ + sector * SECTOR + slot * sizeof(Record); }

  PosFlash f_{};
  uint32_t base_ = 0;
  bool ok_ = false;
  uint32_t seq_ = 0;
  uint8_t sector_ = 0;      // sector holding the newest record
  uint16_t next_ = SLOTS;   // next free slot there (SLOTS = full)
  uint16_t lastPos_ = 0xFFFF;
  uint8_t lastFlags_ = 0xFF;
};
