// Door position and commands, on top of the up/down relay controller.
//
// The relays drive the motor directly and the motor's own limit switches stop
// it at the ends, so the door only moves while a relay is on. Run time then
// tells where the door is: position = start +/- run time / full travel time,
// with separate travel times for opening and closing.
//
// Plain C++ (time is passed in), so the same logic builds into the sketch and
// into the host test in firmware/test/door_test.cpp.
//
// Position is 0 (closed) .. OPEN (open), in 0.01 % steps.
//   - Without a saved position (first boot, or power lost while moving) the
//     position is unknown. A run that lasts a full travel time in one
//     direction must have reached that end, so it becomes known again then.
//   - A move to an end keeps the relay on past the estimated end, so the
//     motor reaches its limit switch even if the estimate drifted or the
//     motor got slower. settleMs() (10 % + 1 s) past the end the door counts
//     as open / closed; the relay stays on until overrunMs() (50 % + 10 s)
//     past the end. While it runs on, a remote press moves the door the other
//     way at once. The position is exact again afterwards. No run lasts
//     longer than that.
//   - goTo() a position between the ends needs a known position.
//
// Remote presses (press() for the first frame, keepAlive() for the repeats
// while the button is held):
//   cycle: open, stop, close, stop ... A move runs to the end by itself.
//   hold:  the motor runs while the button is held (dropout tolerance and
//          the up/down interlock come from RelayCtl).
// The direction is the one that can move: down when fully open, up when
// fully closed, otherwise the opposite of the last move.
#pragma once
#include <stdint.h>

#include "relay_ctl.h"

enum DoorBehavior : uint8_t { DB_HOLD = 1, DB_CYCLE = 2 };
enum DoorState : uint8_t { DS_UNKNOWN, DS_CLOSED, DS_OPEN, DS_STOPPED, DS_OPENING, DS_CLOSING };
enum DoorAction : uint8_t { DA_OPEN, DA_CLOSE, DA_STOP };

// The names double as Home Assistant's cover states.
inline const char* doorStateName(DoorState s) {
  switch (s) {
    case DS_CLOSED: return "closed";
    case DS_OPEN: return "open";
    case DS_STOPPED: return "stopped";
    case DS_OPENING: return "opening";
    case DS_CLOSING: return "closing";
    default: return "unknown";
  }
}
inline const char* doorActionName(DoorAction a) {
  return a == DA_OPEN ? "open" : a == DA_CLOSE ? "close" : "stop";
}

class DoorCtl {
 public:
  static constexpr int32_t OPEN = 10000;

  RelayCtl relays;
  uint32_t openMs = 30000;   // full travel, closed -> open
  uint32_t closeMs = 30000;  // full travel, open -> closed
  DoorBehavior behavior = DB_CYCLE;

  // Called when the door starts moving (true) and when it stops or reaches
  // its end (false), so the caller can save the position. At an end the
  // relay stays on for a while after false (see overrunMs()).
  void (*onMotion)(bool moving) = nullptr;

  // Set the position saved before a reboot.
  void restore(int32_t pos, bool known) {
    pos_ = clamp(pos);
    known_ = known;
  }

  uint32_t travelMs(RelayDir d) const {
    const uint32_t t = d == DIR_UP ? openMs : closeMs;
    return t ? t : 1;
  }
  // How long a move to an end keeps going past the estimated end. By
  // settleMs() the door is normally at its limit and counts as open /
  // closed; the relay stays on until overrunMs(), in case the motor got
  // slower (cold, worn, iced up) and needs longer than the set travel time.
  uint32_t settleMs(RelayDir d) const { return travelMs(d) / 10 + 1000; }
  uint32_t overrunMs(RelayDir d) const { return travelMs(d) / 2 + 10000; }

  // A new press of a learned remote button.
  DoorAction press(uint32_t now, uint32_t token) {
    const RelayDir moving = relays.active();
    if (moving != DIR_NONE && !finishing_) {
      stop(now);
      next_ = dirOpposite(moving);
      return DA_STOP;
    }
    // Idle, or running on at an end: go the way that can move.
    const RelayDir d = nextDir();
    next_ = dirOpposite(d);
    target_ = -1;
    arm();
    if (behavior == DB_HOLD) {
      holdDir_ = d;
      holdToken_ = token;
      relays.hold(d, now, token);
    } else {
      holdDir_ = DIR_NONE;
      relays.run(d, now);
    }
    sync(now);
    return d == DIR_UP ? DA_OPEN : DA_CLOSE;
  }

  // Another frame of the press that started with press(now, token).
  void keepAlive(uint32_t now, uint32_t token) {
    if (behavior != DB_HOLD || holdDir_ == DIR_NONE || token != holdToken_) return;
    relays.hold(holdDir_, now, token);
    sync(now);
  }

  // Move to `target` (0 .. OPEN). The ends always work; a position between
  // them needs a known position (returns false otherwise).
  bool goTo(int32_t target, uint32_t now) {
    target = clamp(target);
    const bool end = target == 0 || target == OPEN;
    if (!end && !known_) return false;
    // Already at that end (or running on there, or set by hand): nothing to do.
    if (end && known_ && pos_ == target && (relays.active() == DIR_NONE || finishing_)) return true;
    RelayDir d;
    if (end) {
      d = target == OPEN ? DIR_UP : DIR_DOWN;
    } else {
      const int32_t p = position(now);
      if (p > target - 50 && p < target + 50) {  // already there (0.5 %)
        stop(now);
        return true;
      }
      d = target > p ? DIR_UP : DIR_DOWN;
    }
    holdDir_ = DIR_NONE;
    target_ = end ? -1 : target;
    next_ = dirOpposite(d);
    arm();
    relays.run(d, now);
    sync(now);
    return true;
  }
  void open(uint32_t now) { goTo(OPEN, now); }
  void close(uint32_t now) { goTo(0, now); }

  void stop(uint32_t now) {
    holdDir_ = DIR_NONE;
    target_ = -1;
    relays.stop(now);
    sync(now);
  }

  // Advance timers; call often.
  void update(uint32_t now) {
    relays.update(now);
    sync(now);
  }

  bool known() const { return known_; }
  // The door is moving, or about to (dead time). False while the relay only
  // runs on at an end.
  bool moving() const { return relays.active() != DIR_NONE && !finishing_; }
  // Current position; meaningful only when known().
  int32_t position(uint32_t now) const { return seg_ != DIR_NONE ? clamp(segPos(now)) : pos_; }

  // Position in whole percent. 0 and 100 mean exactly closed / open.
  uint8_t percent(uint32_t now) const {
    const int32_t p = position(now);
    if (p <= 0) return 0;
    if (p >= OPEN) return 100;
    const int32_t pc = (p + 50) / 100;
    return (uint8_t)(pc < 1 ? 1 : pc > 99 ? 99 : pc);
  }

  DoorState state() const {
    if (!finishing_) {
      const RelayDir a = relays.active();
      if (a == DIR_UP) return DS_OPENING;
      if (a == DIR_DOWN) return DS_CLOSING;
    }
    if (!known_) return DS_UNKNOWN;
    return pos_ >= OPEN ? DS_OPEN : pos_ <= 0 ? DS_CLOSED : DS_STOPPED;
  }

  // Direction the next remote press moves in, when the door isn't moving().
  RelayDir nextDir() const {
    if (known_ && pos_ >= OPEN) return DIR_DOWN;
    if (known_ && pos_ <= 0) return DIR_UP;
    return next_;
  }

 private:
  int32_t pos_ = 0;
  bool known_ = false;
  RelayDir seg_ = DIR_NONE;  // the relay that is on now (one run segment)
  uint32_t segAt_ = 0;       // when it turned on
  int32_t segFrom_ = 0;      // position then (worst case if unknown)
  bool segBlind_ = false;    // the segment started from an unknown position
  bool finishing_ = false;   // past settleMs(): at the end, the relay runs on
  int32_t target_ = -1;      // goTo() target between the ends, -1 = run to the end
  RelayDir next_ = DIR_UP;
  RelayDir holdDir_ = DIR_NONE;
  uint32_t holdToken_ = 0;

  static int32_t clamp(int32_t p) { return p < 0 ? 0 : p > OPEN ? OPEN : p; }

  // Unclamped position of the running segment. `atEnd`: it has reached the
  // end in its direction; `pastEndMs`: for how long.
  int32_t segPos(uint32_t now, bool* atEnd = nullptr, uint32_t* pastEndMs = nullptr) const {
    const uint32_t t = travelMs(seg_);
    const uint32_t ran = now - segAt_;
    const int64_t moved = (int64_t)ran * OPEN / t;
    const int32_t toEnd = seg_ == DIR_UP ? OPEN - segFrom_ : segFrom_;
    if (atEnd) *atEnd = moved >= toEnd;
    if (pastEndMs) {
      const uint32_t endAt = (uint32_t)(((int64_t)toEnd * t + OPEN - 1) / OPEN);
      *pastEndMs = ran > endAt ? ran - endAt : 0;
    }
    const int64_t p = seg_ == DIR_UP ? segFrom_ + moved : segFrom_ - moved;
    return p > 2 * OPEN ? 2 * OPEN : p < -OPEN ? -OPEN : (int32_t)p;
  }

  // A hard limit for RelayCtl, longer than any run this class asks for.
  void arm() {
    const uint32_t longest = openMs > closeMs ? openMs : closeMs;
    relays.maxRunMs = longest + longest / 2 + 10000 + 5000;
  }

  void startSegment(RelayDir on, uint32_t now) {
    seg_ = on;
    segAt_ = now;
    segBlind_ = !known_;
    segFrom_ = known_ ? pos_ : on == DIR_UP ? 0 : OPEN;
    if (onMotion) onMotion(true);
  }

  void endSegment(uint32_t now) {
    bool atEnd = false;
    const int32_t p = segPos(now, &atEnd);
    if (!segBlind_ || atEnd) {
      pos_ = clamp(p);
      known_ = true;
    }
    seg_ = DIR_NONE;
    if (onMotion && !finishing_) onMotion(false);  // else told at settleMs()
    finishing_ = false;
  }

  // Follow the relays: segments start and end with them, and a segment
  // stops at its goTo() target or overrunMs() past the end.
  void sync(uint32_t now) {
    const RelayDir on = relays.upOn() ? DIR_UP : relays.downOn() ? DIR_DOWN : DIR_NONE;
    if (on != seg_) {
      if (seg_ != DIR_NONE) endSegment(now);
      if (on != DIR_NONE) startSegment(on, now);
    }
    if (seg_ != DIR_NONE) {
      bool atEnd = false;
      uint32_t past = 0;
      const int32_t p = segPos(now, &atEnd, &past);
      if (segBlind_ && atEnd) {  // a full travel from anywhere: now we know
        segBlind_ = false;
        known_ = true;
      }
      const bool middle = target_ > 0 && target_ < OPEN && !segBlind_;
      if (!middle && !finishing_ && atEnd && past >= settleMs(seg_)) {
        // The door is at its limit by now: it counts as open / closed, and
        // the relay runs on in case the motor got slower.
        finishing_ = true;
        pos_ = seg_ == DIR_UP ? OPEN : 0;
        known_ = true;
        if (onMotion) onMotion(false);
      }
      const bool done = middle ? (seg_ == DIR_UP ? p >= target_ : p <= target_)
                               : atEnd && past >= overrunMs(seg_);
      if (done) {
        holdDir_ = DIR_NONE;
        relays.stop(now, middle ? "position reached" : seg_ == DIR_UP ? "open" : "closed");
        endSegment(now);
      }
    }
    if (relays.active() == DIR_NONE) target_ = -1;
  }
};
