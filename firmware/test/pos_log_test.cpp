// Host-side test for pos_log.h against a simulated NOR flash: erase sets a
// sector to 0xFF, a write can only clear bits, and a "power cut" can stop a
// write or an erase halfway.
// Build & run: clang++ -std=c++17 -Wall -Wextra -O1 firmware/test/pos_log_test.cpp -o /tmp/pos_log_test && /tmp/pos_log_test
#include <cstdio>
#include <cstring>
#include <random>
#include <string>
#include <vector>

#include "../smilo_bridge/pos_log.h"

static int failures = 0;
static void check(const char* name, bool ok, const std::string& detail = "") {
  std::printf("%-58s %s %s\n", name, ok ? "PASS" : "FAIL", detail.c_str());
  if (!ok) failures++;
}

constexpr uint32_t BASE = 0x200000;  // like FS_PHYS_ADDR on a 4M2M NodeMCU
constexpr uint32_t SIZE = 2 * PosLog::SECTOR;

static std::vector<uint8_t> chip(BASE + SIZE, 0xFF);
static int cutAfterBytes = -1;  // >= 0: the next write/erase stops after this many bytes
static int erases[2] = {0, 0};

static bool fRead(uint32_t a, uint32_t* d, size_t n) {
  std::memcpy(d, &chip[a], n);
  return true;
}
static bool fWrite(uint32_t a, const uint32_t* d, size_t n) {
  const uint8_t* p = reinterpret_cast<const uint8_t*>(d);
  size_t todo = n;
  if (cutAfterBytes >= 0) { todo = (size_t)cutAfterBytes < n ? cutAfterBytes : n; cutAfterBytes = -1; }
  for (size_t i = 0; i < todo; i++) chip[a + i] &= p[i];
  return todo == n;
}
static bool fErase(uint32_t sector) {
  const uint32_t a = sector * PosLog::SECTOR;
  size_t todo = PosLog::SECTOR;
  if (cutAfterBytes >= 0) { todo = (size_t)cutAfterBytes; cutAfterBytes = -1; }
  std::memset(&chip[a], 0xFF, todo);
  erases[(a - BASE) / PosLog::SECTOR]++;
  return todo == PosLog::SECTOR;
}
static const PosFlash FLASH{fRead, fWrite, fErase};

// "Reboot": a fresh PosLog reads what the flash holds.
static bool reboot(PosLog& log, uint16_t& pos, uint8_t& flags) {
  log = PosLog();
  pos = 0xEEEE;
  flags = 0xEE;
  return log.begin(FLASH, BASE, SIZE, pos, flags);
}

int main() {
  uint16_t pos;
  uint8_t flags;
  PosLog log;
  {
    const bool none = !reboot(log, pos, flags);
    log.save(4200, PosLog::KNOWN);
    const bool back = reboot(log, pos, flags) && pos == 4200 && flags == PosLog::KNOWN;
    check("blank flash: nothing, then the saved record comes back", none && back);
  }
  {
    std::mt19937 rng(1);
    bool allOk = true;
    for (int i = 0; i < 3000; i++) {  // ~6 sector swaps each way
      const uint16_t p = rng() % 10001;
      const uint8_t fl = rng() % 4;
      log.save(p, fl);
      if (i % 97 == 0) {
        if (!reboot(log, pos, flags) || pos != p || flags != fl) allOk = false;
      }
    }
    check("3000 saves across sector swaps, reboots in between", allOk,
          "(erases " + std::to_string(erases[0]) + " / " + std::to_string(erases[1]) + ")");
  }
  {
    // Power cut in the middle of a record: the previous record wins, and the
    // next save skips the torn slot.
    reboot(log, pos, flags);
    log.save(1111, PosLog::KNOWN);
    bool allOk = true;
    for (int cut = 0; cut < 16; cut++) {
      cutAfterBytes = cut;
      log.save(2222 + cut, PosLog::MOVING);
      if (!reboot(log, pos, flags) || pos != 1111 || flags != PosLog::KNOWN) allOk = false;
      log.save(3333, PosLog::KNOWN);
      if (!reboot(log, pos, flags) || pos != 3333) allOk = false;
      log.save(1111, PosLog::KNOWN);
    }
    check("torn write: previous record wins, next save works", allOk);
  }
  {
    // Power cut during the erase of the other sector: the newest record of the
    // full sector stays readable.
    reboot(log, pos, flags);
    int guard = 0;
    uint16_t last = 0;
    // Fill until the next save would erase.
    while (guard++ < 600) {
      last = (uint16_t)(guard * 7);
      log.save(last, PosLog::KNOWN);
      PosLog probe;
      uint16_t pp;
      uint8_t ff;
      probe.begin(FLASH, BASE, SIZE, pp, ff);
      // When the newest record is in the last slot of its sector, stop.
      bool lastSlot = false;
      for (int s = 0; s < 2; s++) {
        const uint32_t a = BASE + s * PosLog::SECTOR + PosLog::SECTOR - 16;
        uint16_t v;
        std::memcpy(&v, &chip[a + 8], 2);
        if (v == last && chip[a] != 0xFF) lastSlot = true;
      }
      if (lastSlot) break;
    }
    cutAfterBytes = 1000;  // the erase stops after 1000 bytes
    log.save(9999, PosLog::KNOWN);
    const bool kept = reboot(log, pos, flags) && pos == last;
    log.save(5555, PosLog::KNOWN);
    const bool after = reboot(log, pos, flags) && pos == 5555;
    check("power cut during an erase: the last record survives", kept && after,
          "(read " + std::to_string(pos) + ")");
  }
  {
    // Old filesystem data in the area: ignored, and the first save erases.
    std::mt19937 rng(9);
    for (uint32_t i = BASE; i < BASE + SIZE; i++) chip[i] = (uint8_t)rng();
    const bool none = !reboot(log, pos, flags);
    log.save(7777, PosLog::KNOWN | PosLog::MOVING);
    const bool back = reboot(log, pos, flags) && pos == 7777 && flags == (PosLog::KNOWN | PosLog::MOVING);
    check("garbage in the area: ignored, first save starts clean", none && back);
  }
  {
    PosLog small;
    const bool refused = !small.begin(FLASH, BASE, PosLog::SECTOR, pos, flags) && !small.ok() &&
                         !small.save(1, PosLog::KNOWN);
    check("no room (filesystem area under 8 KB): disabled", refused);
  }

  std::printf("\n%s\n", failures ? "SOME TESTS FAILED" : "ALL TESTS PASSED");
  return failures ? 1 : 0;
}
