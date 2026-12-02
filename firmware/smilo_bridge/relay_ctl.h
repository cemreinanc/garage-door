// Up/down relay controller with interlock, pulse, timed run and hold modes.
//
// Plain C++ (time is passed in), so the same logic builds into the sketch and
// into the host test in firmware/test/relay_test.cpp.
//
// Safety rules, whatever the caller does:
//   - Up and down are never on together.
//   - Reversing (or restarting) waits `deadMs` with both relays off, so a
//     motor wired straight to the relays never sees a hard reversal.
//   - A hold or timed run never lasts longer than `maxRunMs`.
//
// Hold mode follows a held remote button: every received frame calls
// hold() with a token that identifies the press (the rolling code). The relay
// releases `holdGapMs` after the last frame, so a few lost frames don't stop
// the motor. If frames of the SAME press come back after a longer dropout,
// the relay restarts in the same direction. A press that hit maxRunMs, or
// was stopped, stays stopped until a new press (new token).
#pragma once
#include <stdint.h>

enum RelayDir : uint8_t { DIR_NONE = 0, DIR_UP = 1, DIR_DOWN = 2 };

inline RelayDir dirOpposite(RelayDir d) { return d == DIR_UP ? DIR_DOWN : DIR_UP; }
inline const char* dirName(RelayDir d) {
  return d == DIR_UP ? "up" : d == DIR_DOWN ? "down" : "none";
}

class RelayCtl {
 public:
  uint32_t deadMs = 300;      // both off this long before any relay turns on again
  uint32_t pulseMs = 600;     // pulse(): like a short button press
  uint32_t holdGapMs = 500;   // hold(): release this long after the last keep-alive
  uint32_t maxRunMs = 30000;  // hold()/run(): hard limit per activation

  // Called whenever a relay turns on or off: on = the relay now on (or
  // DIR_NONE), why = short reason for the log.
  void (*onChange)(RelayDir on, const char* why) = nullptr;

  // Short press: `d` on for pulseMs.
  void pulse(RelayDir d, uint32_t now) { start(d, now, MODE_TIMED, pulseMs, 0); }

  // Timed run: `d` on for maxRunMs or until stop() / another command.
  void run(RelayDir d, uint32_t now) { start(d, now, MODE_TIMED, maxRunMs, 0); }

  // Start or keep alive a hold of `d` for the press identified by `token`.
  void hold(RelayDir d, uint32_t now, uint32_t token) {
    if (locked_ && token == lockedToken_) return;  // this press was stopped
    holdUntil_ = now + holdGapMs;  // before start(): its update() checks it
    if (mode_ == MODE_HOLD && want_ == d && token_ == token) return;
    start(d, now, MODE_HOLD, maxRunMs, token);
  }

  // Everything off. A hold's press stays stopped until a new token.
  void stop(uint32_t now) {
    if (mode_ == MODE_HOLD) lock(token_);
    if (want_ != DIR_NONE || on_ != DIR_NONE) off(now, "stopped");
  }

  // Advance timers; call often (every loop, and between transmit frames).
  void update(uint32_t now) {
    if (want_ != DIR_NONE && on_ == DIR_NONE) {
      if (mode_ == MODE_HOLD && after(now, holdUntil_)) {
        want_ = DIR_NONE;  // released before the dead time ran out
        return;
      }
      if (after(now, deadUntil_)) {
        on_ = want_;
        onAt_ = now;
        notify(on_, "on");
      }
      return;
    }
    if (on_ == DIR_NONE) return;
    if (mode_ == MODE_TIMED) {
      if (after(now, onAt_ + duration_)) off(now, duration_ == maxRunMs ? "run time over" : "pulse done");
    } else {
      if (after(now, holdUntil_)) {
        off(now, "released");
      } else if (after(now, onAt_ + maxRunMs)) {
        lock(token_);
        off(now, "max run time, release the button");
      }
    }
  }

  bool upOn() const { return on_ == DIR_UP; }
  bool downOn() const { return on_ == DIR_DOWN; }
  RelayDir active() const { return on_ != DIR_NONE ? on_ : want_; }  // on, or waiting to turn on

 private:
  enum Mode : uint8_t { MODE_TIMED, MODE_HOLD };

  static bool after(uint32_t now, uint32_t t) { return (int32_t)(now - t) >= 0; }

  void start(RelayDir d, uint32_t now, Mode m, uint32_t duration, uint32_t token) {
    if (d == DIR_NONE) {
      stop(now);
      return;
    }
    if (on_ != DIR_NONE && on_ != d) off(now, "reversing");
    mode_ = m;
    duration_ = duration;
    token_ = token;
    if (m != MODE_HOLD) locked_ = false;
    want_ = d;
    if (on_ == d) onAt_ = now;  // same direction already on: restart its timer
    update(now);
  }

  void off(uint32_t now, const char* why) {
    const bool wasOn = on_ != DIR_NONE;
    on_ = DIR_NONE;
    want_ = DIR_NONE;
    deadUntil_ = now + deadMs;
    if (wasOn) notify(DIR_NONE, why);
  }

  void lock(uint32_t token) {
    locked_ = true;
    lockedToken_ = token;
  }

  void notify(RelayDir on, const char* why) {
    if (onChange) onChange(on, why);
  }

  RelayDir on_ = DIR_NONE;
  RelayDir want_ = DIR_NONE;
  Mode mode_ = MODE_TIMED;
  uint32_t duration_ = 0;
  uint32_t token_ = 0;
  uint32_t onAt_ = 0;
  uint32_t holdUntil_ = 0;
  uint32_t deadUntil_ = 0;
  bool locked_ = false;
  uint32_t lockedToken_ = 0;
};

// One-button "cycle" behavior, like a garage door opener:
//   press -> open (up), press -> stop, press -> close (down), press -> stop ...
// "Open"/"close" latch a relay on with run(): it stays on until the next press
// (stop) or until maxRunMs. Once a run has timed out the door is assumed to be
// at its end, so the next press starts the opposite direction instead of
// being a stop. `next` is the direction the next move will take.
enum CycleAction : uint8_t { CYCLE_UP, CYCLE_DOWN, CYCLE_STOP };

inline const char* cycleActionName(CycleAction a) {
  return a == CYCLE_UP ? "up" : a == CYCLE_DOWN ? "down" : "stop";
}

inline CycleAction cyclePress(RelayCtl& r, RelayDir& next, uint32_t now) {
  const RelayDir moving = r.active();
  if (moving != DIR_NONE) {
    r.stop(now);
    next = dirOpposite(moving);
    return CYCLE_STOP;
  }
  const RelayDir d = next == DIR_NONE ? DIR_UP : next;
  r.run(d, now);
  next = dirOpposite(d);
  return d == DIR_UP ? CYCLE_UP : CYCLE_DOWN;
}
