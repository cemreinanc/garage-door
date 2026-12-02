// Host-side test for relay_ctl.h. Simulates time in 1 ms steps and checks
// the interlock invariant (never both on) at every step.
// Build & run: clang++ -std=c++17 -Wall -Wextra -O1 firmware/test/relay_test.cpp -o /tmp/relay_test && /tmp/relay_test
#include <cstdio>
#include <functional>
#include <random>
#include <string>
#include <vector>

#include "../smilo_bridge/relay_ctl.h"

static int failures = 0;
static void check(const char* name, bool ok, const std::string& detail = "") {
  std::printf("%-52s %s %s\n", name, ok ? "PASS" : "FAIL", detail.c_str());
  if (!ok) failures++;
}

struct Sim {
  RelayCtl ctl;
  uint32_t now = 1000;
  bool bothOn = false;
  bool hardReverse = false;  // went up->down (or down->up) without deadMs off
  RelayDir lastOn = DIR_NONE;
  uint32_t lastOffAt = 0;
  // ms each relay was on
  uint32_t upMs = 0, downMs = 0;

  void step(uint32_t ms, const std::function<void(uint32_t)>& each = nullptr) {
    for (uint32_t i = 0; i < ms; i++) {
      now++;
      if (each) each(now);
      ctl.update(now);
      observe();
    }
  }
  void observe() {
    if (ctl.upOn() && ctl.downOn()) bothOn = true;
    const RelayDir cur = ctl.upOn() ? DIR_UP : ctl.downOn() ? DIR_DOWN : DIR_NONE;
    if (cur != DIR_NONE && lastOn == DIR_NONE && now - lastOffAt < ctl.deadMs && lastOffAt != 0)
      hardReverse = true;
    if (cur == DIR_NONE && lastOn != DIR_NONE) lastOffAt = now;
    if (cur != DIR_NONE && lastOn != DIR_NONE && cur != lastOn) hardReverse = true;
    lastOn = cur;
    if (ctl.upOn()) upMs++;
    if (ctl.downOn()) downMs++;
  }
};

int main() {
  {
    Sim s;
    s.ctl.pulse(DIR_UP, s.now);
    s.observe();
    const bool onNow = s.ctl.upOn();
    s.step(599);
    const bool still = s.ctl.upOn();
    s.step(2);
    check("pulse: up on at once, off after 600 ms", onNow && still && !s.ctl.upOn() && !s.bothOn,
          "(up " + std::to_string(s.upMs) + " ms)");
  }
  {
    Sim s;
    s.ctl.run(DIR_UP, s.now);
    s.step(1000);
    s.ctl.run(DIR_DOWN, s.now);  // reverse mid-run
    s.observe();
    const bool bothOffNow = !s.ctl.upOn() && !s.ctl.downOn();
    s.step(299);
    const bool stillOff = !s.ctl.downOn();
    s.step(2);
    check("reverse: up off at once, down on after 300 ms dead time",
          bothOffNow && stillOff && s.ctl.downOn() && !s.bothOn && !s.hardReverse);
  }
  {
    // Hold with keep-alives every 100 ms for 2 s, then release.
    Sim s;
    s.ctl.hold(DIR_UP, s.now, 0xAAAA);
    s.observe();
    uint32_t t0 = s.now;
    s.step(2000, [&](uint32_t n) { if ((n - t0) % 100 == 0) s.ctl.hold(DIR_UP, n, 0xAAAA); });
    const bool onAfter2s = s.ctl.upOn();
    s.step(450);
    const bool onDuringGap = s.ctl.upOn();
    s.step(100);
    check("hold: stays on while frames arrive, releases 500 ms after the last",
          onAfter2s && onDuringGap && !s.ctl.upOn(), "(up " + std::to_string(s.upMs) + " ms)");
  }
  {
    // Lost frames: a 400 ms dropout (< 500 ms gap) must not stop the motor.
    Sim s;
    s.ctl.hold(DIR_DOWN, s.now, 7);
    uint32_t t0 = s.now;
    bool everOff = false;
    s.step(3000, [&](uint32_t n) {
      const uint32_t t = n - t0;
      const bool dropout = t > 1000 && t < 1400;
      if (!dropout && t % 100 == 0) s.ctl.hold(DIR_DOWN, n, 7);
      if (t > 10 && t < 2900 && !s.ctl.downOn()) everOff = true;
    });
    check("hold: 400 ms of lost frames doesn't stop it", !everOff);
  }
  {
    // Long dropout (800 ms) on the SAME press: releases, then resumes the
    // same direction when frames come back.
    Sim s;
    s.ctl.hold(DIR_UP, s.now, 42);
    uint32_t t0 = s.now;
    bool sawOff = false, resumedUp = false;
    s.step(3000, [&](uint32_t n) {
      const uint32_t t = n - t0;
      const bool dropout = t > 1000 && t < 1800;
      if (!dropout && t % 100 == 0) s.ctl.hold(DIR_UP, n, 42);
      if (t > 1600 && t < 1800 && !s.ctl.upOn()) sawOff = true;
      if (t > 2300 && s.ctl.upOn()) resumedUp = true;
    });
    check("hold: long dropout releases, same press resumes same way",
          sawOff && resumedUp && s.downMs == 0 && !s.hardReverse);
  }
  {
    // Max run: holding for 40 s stops at 30 s and stays stopped for that press.
    Sim s;
    s.ctl.hold(DIR_UP, s.now, 99);
    uint32_t t0 = s.now;
    s.step(40000, [&](uint32_t n) { if ((n - t0) % 100 == 0) s.ctl.hold(DIR_UP, n, 99); });
    const uint32_t ran = s.upMs;
    const bool offAtEnd = !s.ctl.upOn();
    // A NEW press (new token) works again.
    s.ctl.hold(DIR_UP, s.now, 100);
    s.step(400);
    check("hold: max run 30 s, same press can't restart, new press can",
          ran >= 29990 && ran <= 30010 && offAtEnd && s.ctl.upOn(),
          "(ran " + std::to_string(ran) + " ms)");
  }
  {
    // stop() during a hold: frames of that press are ignored afterwards.
    Sim s;
    s.ctl.hold(DIR_DOWN, s.now, 5);
    uint32_t t0 = s.now;
    s.step(1000, [&](uint32_t n) { if ((n - t0) % 100 == 0) s.ctl.hold(DIR_DOWN, n, 5); });
    s.ctl.stop(s.now);
    s.step(1000, [&](uint32_t n) { if ((n - t0) % 100 == 0) s.ctl.hold(DIR_DOWN, n, 5); });
    check("stop: cuts a hold, the same press stays stopped", !s.ctl.downOn() && s.downMs < 1010);
  }
  {
    // run() (HA press in hold mode) lasts maxRun unless stopped.
    Sim s;
    s.ctl.maxRunMs = 5000;
    s.ctl.run(DIR_UP, s.now);
    s.step(5100);
    const uint32_t ran = s.upMs;
    s.ctl.run(DIR_DOWN, s.now);
    s.step(1000);
    s.ctl.stop(s.now);
    s.step(10);
    check("run: lasts maxRun, stop() cuts it", ran >= 4990 && ran <= 5010 && !s.ctl.downOn(),
          "(ran " + std::to_string(ran) + " ms)");
  }
  {
    // Released during the dead time: never turns on. (Only possible when the
    // hold gap is shorter than the dead time.)
    Sim s;
    s.ctl.holdGapMs = 200;
    s.ctl.run(DIR_UP, s.now);
    s.step(500);
    s.ctl.hold(DIR_DOWN, s.now, 1);  // reverse: down waits 300 ms
    s.step(700);                     // no keep-alives: released at +200
    check("hold released during dead time never turns on", s.downMs == 0 && !s.ctl.downOn());
  }
  {
    // Cycle: open, stop, close, stop, open ... with presses inside the run time.
    Sim s;
    s.ctl.maxRunMs = 20000;
    RelayDir next = DIR_UP;
    std::string seq;
    auto press = [&] { seq += cycleActionName(cyclePress(s.ctl, next, s.now)); seq += ' '; s.observe(); };
    press();            // open
    s.step(5000);
    const bool upRunning = s.ctl.upOn();
    press();            // stop
    s.step(1000);
    press();            // close (after the 300 ms dead time)
    s.step(400);
    const bool downRunning = s.ctl.downOn();
    s.step(2000);
    press();            // stop
    s.step(1000);
    press();            // open again
    s.step(400);
    check("cycle: open, stop, close, stop, open", seq == "up stop down stop up " && upRunning &&
          downRunning && s.ctl.upOn() && !s.bothOn && !s.hardReverse, "(" + seq + ")");
  }
  {
    // Cycle timeout: if nobody presses stop, the run ends after maxRun and the
    // next press is the opposite move, not a stop.
    Sim s;
    s.ctl.maxRunMs = 20000;
    RelayDir next = DIR_UP;
    cyclePress(s.ctl, next, s.now);  // open
    s.step(20100);                   // run time over: relay off by itself
    const bool offAfterTimeout = !s.ctl.upOn();
    const CycleAction a = cyclePress(s.ctl, next, s.now);
    s.step(400);
    check("cycle: after the run times out, next press closes (not stop)",
          offAfterTimeout && a == CYCLE_DOWN && s.ctl.downOn(), "(up " + std::to_string(s.upMs) + " ms)");
  }
  {
    // Cycle press during the dead time (relay pending) counts as moving: stop.
    Sim s;
    RelayDir next = DIR_UP;
    s.ctl.run(DIR_DOWN, s.now);
    s.step(100);
    s.ctl.run(DIR_UP, s.now);  // reversing: up waits for the dead time
    const CycleAction a = cyclePress(s.ctl, next, s.now);
    s.step(1000);
    check("cycle: press while a move is pending stops it", a == CYCLE_STOP && !s.ctl.upOn() && next == DIR_DOWN);
  }
  {
    // Fuzz: random commands every few ms for 10 minutes of sim time.
    Sim s;
    std::mt19937 rng(2024);
    uint32_t token = 1;
    s.step(600000, [&](uint32_t n) {
      if (rng() % 37) return;
      const RelayDir d = (rng() & 1) ? DIR_UP : DIR_DOWN;
      switch (rng() % 7) {
        case 0: s.ctl.pulse(d, n); break;
        case 1: s.ctl.run(d, n); break;
        case 2: s.ctl.stop(n); break;
        case 5: { static RelayDir nx = DIR_UP; cyclePress(s.ctl, nx, n); } break;
        case 3: token += rng() % 3 == 0; s.ctl.hold(d, n, token); break;
        default: s.ctl.hold(d, n, token); break;
      }
    });
    check("fuzz 10 min: never both on, never a hard reversal", !s.bothOn && !s.hardReverse,
          "(up " + std::to_string(s.upMs / 1000) + " s, down " + std::to_string(s.downMs / 1000) + " s)");
  }

  std::printf("\n%s\n", failures ? "SOME TESTS FAILED" : "ALL TESTS PASSED");
  return failures ? 1 : 0;
}
