// Host-side test for door_ctl.h. Simulates a real door next to the
// controller (it moves while a relay is on and stops at its limit switches)
// in 1 ms steps, and checks that the estimate follows it.
// Build & run: clang++ -std=c++17 -Wall -Wextra -O1 firmware/test/door_test.cpp -o /tmp/door_test && /tmp/door_test
#include <cmath>
#include <cstdio>
#include <functional>
#include <random>
#include <string>

#include "../smilo_bridge/door_ctl.h"

static int failures = 0;
static void check(const char* name, bool ok, const std::string& detail = "") {
  std::printf("%-60s %s %s\n", name, ok ? "PASS" : "FAIL", detail.c_str());
  if (!ok) failures++;
}

static constexpr int32_t OPEN = DoorCtl::OPEN;

struct Sim {
  DoorCtl ctl;
  uint32_t now = 1000;
  double real = 0;                   // the actual door, 0 .. OPEN
  uint32_t realOpenMs = 30000;       // its actual travel times
  uint32_t realCloseMs = 30000;
  bool bothOn = false;
  int32_t worstErr = 0;              // largest |estimate - real| while known
  bool falseEnd = false;             // claimed open/closed while it wasn't
  uint32_t upMs = 0, downMs = 0;
  uint32_t longestRun = 0, run = 0;
  int motionStarts = 0, motionStops = 0;

  explicit Sim(int32_t realStart = 0) : real(realStart) {}

  void step(uint32_t ms, const std::function<void(uint32_t)>& each = nullptr) {
    for (uint32_t i = 0; i < ms; i++) {
      now++;
      if (each) each(now);
      ctl.update(now);
      observe();
    }
  }
  void observe() {
    const bool up = ctl.relays.upOn(), down = ctl.relays.downOn();
    if (up && down) bothOn = true;
    if (up) { real += (double)OPEN / realOpenMs; upMs++; }
    if (down) { real -= (double)OPEN / realCloseMs; downMs++; }
    if (real > OPEN) real = OPEN;
    if (real < 0) real = 0;
    run = (up || down) ? run + 1 : 0;
    if (run > longestRun) longestRun = run;
    if (ctl.known()) {
      const int32_t err = std::abs(ctl.position(now) - (int32_t)std::lround(real));
      if (err > worstErr) worstErr = err;
    }
    const DoorState st = ctl.state();
    if ((st == DS_OPEN && real < OPEN - 1) || (st == DS_CLOSED && real > 1)) falseEnd = true;
  }
  // Step until both relays are off and nothing is pending (at most `limit` ms).
  uint32_t settle(uint32_t limit = 120000) {
    uint32_t t = 0;
    while (ctl.relays.active() != DIR_NONE && t < limit) { step(1); t++; }
    return t;
  }
  std::string pct() const { return std::to_string(ctl.percent(now)) + "%"; }
};

static Sim* motionSim = nullptr;
static void countMotion(bool moving) {
  if (moving) motionSim->motionStarts++;
  else motionSim->motionStops++;
}

int main() {
  {
    Sim s(3000);  // door at 30 %, controller doesn't know
    const bool unknownAtBoot = !s.ctl.known() && s.ctl.state() == DS_UNKNOWN;
    s.ctl.open(s.now);
    const uint32_t ran = s.settle();
    check("unknown: open runs a full travel + overrun, then knows it's open",
          unknownAtBoot && s.ctl.known() && s.ctl.state() == DS_OPEN && s.ctl.percent(s.now) == 100 &&
              s.real == OPEN && ran >= 55000 && ran <= 55400,
          "(ran " + std::to_string(ran) + " ms)");
  }
  {
    Sim s(OPEN);
    s.ctl.restore(OPEN, true);
    s.ctl.close(s.now);
    s.step(15000);
    const bool closingHalf = s.ctl.state() == DS_CLOSING && s.ctl.percent(s.now) == 50;
    const uint32_t ran = 15000 + s.settle();
    check("close from open: 50 % halfway, closed after travel + overrun",
          closingHalf && s.ctl.state() == DS_CLOSED && s.ctl.percent(s.now) == 0 && s.real == 0 &&
              ran >= 55000 && ran <= 55400 && s.worstErr <= 10,
          "(ran " + std::to_string(ran) + " ms, worst error " + std::to_string(s.worstErr) + ")");
  }
  {
    Sim s(0);
    s.ctl.openMs = s.realOpenMs = 20000;
    s.ctl.closeMs = s.realCloseMs = 15000;
    s.ctl.restore(0, true);
    s.ctl.open(s.now);
    s.step(10000);
    s.ctl.stop(s.now);
    s.step(10);
    const std::string afterOpen = s.pct();
    s.ctl.close(s.now);
    s.step(300 + 3750);  // dead time, then a quarter of the closing travel
    s.ctl.stop(s.now);
    s.step(10);
    check("separate open / close travel times", afterOpen == "50%" && s.pct() == "25%" && s.worstErr <= 10,
          "(" + afterOpen + " then " + s.pct() + ")");
  }
  {
    Sim s(0);
    s.ctl.restore(0, true);
    const bool ok = s.ctl.goTo(4000, s.now);
    s.settle();
    const bool at40 = s.ctl.state() == DS_STOPPED && s.ctl.percent(s.now) == 40 && std::fabs(s.real - 4000) < 20;
    s.ctl.goTo(1500, s.now);
    s.settle();
    check("goTo 40 % then 15 %: stops there", ok && at40 && s.ctl.percent(s.now) == 15 && std::fabs(s.real - 1500) < 20,
          "(now " + s.pct() + ", real " + std::to_string((int)s.real) + ")");
  }
  {
    Sim s(OPEN);
    s.ctl.restore(OPEN, true);
    s.ctl.open(s.now);
    s.step(1000);
    check("open when it's known to be open: the motor stays off", s.upMs == 0 && s.ctl.state() == DS_OPEN);
  }
  {
    Sim s(5000);
    const bool refused = !s.ctl.goTo(4000, s.now);
    s.step(1000);
    check("goTo a middle position is refused while unknown", refused && s.upMs == 0 && s.downMs == 0);
  }
  {
    Sim s(5000);
    s.ctl.open(s.now);
    s.step(5000);
    s.ctl.stop(s.now);
    s.step(10);
    const bool stillUnknown = !s.ctl.known() && s.ctl.state() == DS_UNKNOWN;
    s.ctl.close(s.now);
    s.settle();
    check("unknown: a partial run stays unknown, a full one fixes it",
          stillUnknown && s.ctl.known() && s.ctl.state() == DS_CLOSED && s.real == 0);
  }
  {
    // Cycle: open, stop, close, stop, open; at an end the press goes the other way.
    Sim s(0);
    s.ctl.restore(0, true);
    std::string seq;
    auto press = [&](uint32_t token) { seq += doorActionName(s.ctl.press(s.now, token)); seq += ' '; };
    press(1);
    s.step(6000);
    press(2);
    s.step(1000);
    const std::string at = s.pct();
    press(3);
    s.step(3000);
    press(4);
    s.step(1000);
    press(5);
    s.settle();
    const bool open = s.ctl.state() == DS_OPEN;
    press(6);
    s.settle();
    const bool closed = s.ctl.state() == DS_CLOSED;
    press(7);
    s.step(400);
    check("cycle: open stop close stop open; open -> close; closed -> open",
          seq == "open stop close stop open close open " && at == "20%" && open && closed &&
              s.ctl.relays.upOn() && s.worstErr <= 10 && !s.bothOn,
          "(" + seq + ", stopped at " + at + ")");
  }
  {
    // Hold: runs while frames arrive (every 100 ms), releases after the hold gap.
    Sim s(0);
    s.ctl.behavior = DB_HOLD;
    s.ctl.restore(0, true);
    const DoorAction a = s.ctl.press(s.now, 77);
    const uint32_t t0 = s.now;
    s.step(6000, [&](uint32_t n) { if ((n - t0) % 100 == 0) s.ctl.keepAlive(n, 77); });
    s.settle();
    const DoorAction b = s.ctl.press(s.now, 78);  // next press: the other way
    s.step(400);
    check("hold: moves while held, next press reverses",
          a == DA_OPEN && b == DA_CLOSE && s.upMs >= 6400 && s.upMs <= 6600 && s.ctl.relays.downOn() &&
              s.worstErr <= 10,
          "(up " + std::to_string(s.upMs) + " ms)");
  }
  {
    // Hold to the end: stops overrun past the end, and holding on doesn't restart it.
    Sim s(8000);
    s.ctl.behavior = DB_HOLD;
    s.ctl.restore(8000, true);
    s.ctl.press(s.now, 9);
    const uint32_t t0 = s.now;
    s.step(45000, [&](uint32_t n) { if ((n - t0) % 100 == 0) s.ctl.keepAlive(n, 9); });
    check("hold: stops past the end, the held press can't restart it",
          s.ctl.state() == DS_OPEN && s.real == OPEN && s.upMs >= 30990 && s.upMs <= 31100,
          "(up " + std::to_string(s.upMs) + " ms)");
  }
  {
    // Hold mode: a press while an open() runs stops it, and its frames don't restart.
    Sim s(0);
    s.ctl.behavior = DB_HOLD;
    s.ctl.restore(0, true);
    s.ctl.open(s.now);
    s.step(3000);
    const DoorAction a = s.ctl.press(s.now, 50);
    const uint32_t t0 = s.now;
    s.step(3000, [&](uint32_t n) { if ((n - t0) % 100 == 0) s.ctl.keepAlive(n, 50); });
    check("hold: press during a run stops it for good", a == DA_STOP && s.ctl.state() == DS_STOPPED &&
          s.upMs <= 3010 && s.downMs == 0);
  }
  {
    // Reversing: the 300 ms dead time doesn't count as movement.
    Sim s(0);
    s.ctl.restore(0, true);
    s.ctl.open(s.now);
    s.step(9000);
    s.ctl.close(s.now);
    s.step(150);
    const bool deadNow = !s.ctl.relays.upOn() && !s.ctl.relays.downOn() && s.ctl.state() == DS_CLOSING;
    const std::string mid = s.pct();
    s.settle();
    check("reverse: dead time doesn't move the estimate, then closes",
          deadNow && mid == "30%" && s.ctl.state() == DS_CLOSED && s.real == 0 && s.worstErr <= 10,
          "(" + mid + " at the turn)");
  }
  {
    // The real door is 8 % slower than configured: the ends still come true.
    Sim s(0);
    s.realOpenMs = s.realCloseMs = 32400;
    s.ctl.restore(0, true);
    for (int i = 0; i < 5; i++) {  // drift builds up over partial moves
      s.ctl.goTo(6000, s.now);
      s.settle();
      s.ctl.goTo(2000, s.now);
      s.settle();
    }
    s.ctl.open(s.now);
    s.settle();
    const bool openTrue = s.real == OPEN;
    s.ctl.close(s.now);
    s.settle();
    check("drift: a door 8 % slower still reaches both ends",
          openTrue && s.real == 0 && s.ctl.state() == DS_CLOSED && !s.falseEnd);
  }
  {
    // At the end: open after 10 % + 1 s, relay on until 50 % + 10 s, and a
    // press then goes the other way at once.
    Sim s(0);
    motionSim = &s;
    s.ctl.onMotion = countMotion;
    s.ctl.restore(0, true);
    s.ctl.press(s.now, 1);
    s.step(30000 + 4000 - 50);
    const bool notYet = s.ctl.state() == DS_OPENING && s.ctl.moving() && s.motionStops == 0;
    s.step(100);
    const bool openNow = s.ctl.state() == DS_OPEN && !s.ctl.moving() && s.ctl.relays.upOn() &&
                         s.ctl.percent(s.now) == 100 && s.ctl.nextDir() == DIR_DOWN && s.motionStops == 1;
    s.ctl.open(s.now);  // already open: changes nothing
    s.step(10000);
    const bool runsOn = s.ctl.relays.upOn() && s.ctl.state() == DS_OPEN;
    const DoorAction a = s.ctl.press(s.now, 2);
    s.step(400);
    check("end: open after 10 % + 1 s, runs on, a press then closes",
          notYet && openNow && runsOn && a == DA_CLOSE && s.ctl.relays.downOn() && s.ctl.state() == DS_CLOSING &&
              s.motionStarts == 2 && s.motionStops == 1 && !s.bothOn,
          "(" + std::to_string(s.motionStarts) + " starts, " + std::to_string(s.motionStops) + " stops)");
    s.ctl.onMotion = nullptr;
  }
  {
    // Left alone, the relay goes off 50 % + 10 s past the end, with no second "stopped".
    Sim s(0);
    motionSim = &s;
    s.ctl.onMotion = countMotion;
    s.ctl.restore(0, true);
    s.ctl.open(s.now);
    const uint32_t ran = s.settle();
    check("end: relay off 50 % + 10 s past the end, one stop reported",
          ran >= 55000 && ran <= 55100 && s.ctl.state() == DS_OPEN && s.motionStarts == 1 && s.motionStops == 1,
          "(ran " + std::to_string(ran) + " ms)");
    s.ctl.onMotion = nullptr;
  }
  {
    // The motor got 50 % slower than the set times: the long run-on still
    // takes it to both limits, and the position is right again afterwards.
    Sim s(0);
    s.realOpenMs = s.realCloseMs = 45000;
    s.ctl.restore(0, true);
    s.ctl.open(s.now);
    s.settle();
    const bool openTrue = s.real == OPEN && s.ctl.state() == DS_OPEN;
    s.ctl.close(s.now);
    s.settle();
    check("slow motor: a door 50 % slower still reaches both ends",
          openTrue && s.real == 0 && s.ctl.state() == DS_CLOSED);
  }
  {
    Sim s(0);
    motionSim = &s;
    s.ctl.onMotion = countMotion;
    s.ctl.restore(0, true);
    s.ctl.open(s.now);
    s.step(5000);
    s.ctl.close(s.now);
    s.settle();
    check("onMotion: one start and one stop per relay run",
          s.motionStarts == 2 && s.motionStops == 2,
          "(" + std::to_string(s.motionStarts) + " starts, " + std::to_string(s.motionStops) + " stops)");
  }
  {
    // Fuzz: random commands 0-40 s apart for 2 hours, starting from an
    // unknown spot. Hold presses send frames for 0-40 s, with lost frames.
    Sim s(4321);
    std::mt19937 rng(7);
    uint32_t token = 1, holdToken = 0, holdUntil = 0, nextCmd = s.now + 100;
    int ends = 0;
    s.step(7200000, [&](uint32_t n) {
      if (holdToken && (int32_t)(n - holdUntil) < 0 && n % 100 == 0 && rng() % 8) s.ctl.keepAlive(n, holdToken);
      if ((int32_t)(n - nextCmd) < 0) return;
      nextCmd = n + 50 + rng() % 40000;
      if (s.ctl.state() == DS_OPEN || s.ctl.state() == DS_CLOSED) ends++;
      switch (rng() % 9) {
        case 0: s.ctl.open(n); break;
        case 1: s.ctl.close(n); break;
        case 2: s.ctl.stop(n); break;
        case 3: s.ctl.goTo((int32_t)(rng() % (OPEN + 1)), n); break;
        case 4: s.ctl.behavior = (rng() & 1) ? DB_HOLD : DB_CYCLE; break;
        default:
          holdToken = ++token;
          holdUntil = n + rng() % 40000;
          s.ctl.press(n, holdToken);
          break;
      }
    });
    check("fuzz 2 h: never both on, estimate follows, ends are true",
          !s.bothOn && s.worstErr <= 10 && !s.falseEnd && s.longestRun <= 55400 && ends > 20,
          "(worst error " + std::to_string(s.worstErr) + ", longest run " + std::to_string(s.longestRun) +
              " ms, at an end " + std::to_string(ends) + "x)");
  }

  std::printf("\n%s\n", failures ? "SOME TESTS FAILED" : "ALL TESTS PASSED");
  return failures ? 1 : 0;
}
