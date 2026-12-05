// Smilo bridge: Nice Smilo (KeeLoq) remotes -> NodeMCU -> door motor.
//
// Up to four learned Smilo remotes (one button each) operate a door whose
// tubular motor is driven directly by two relays, UP and DOWN. The motor's
// own limit switches stop it at the ends. The bridge is the only thing that
// runs the motor, so run time tells where the door is: it tracks the
// position (door_ctl.h), shows it on the web page, reports it to Home
// Assistant as a cover with a position, and can move to a given position.
//
// A remote press does what 'behavior' says:
//   cycle (default): open, stop, close, stop ... like a garage door opener
//   hold: the motor runs while the button is held (with dropout tolerance)
// Home Assistant: MQTT discovery when MQTT_HOST is set in secrets.h.
//
// Hardware
//   WL101-341 receiver: VCC -> 3V3, GND -> GND, DATA -> D2
//     antenna: 17.3 cm straight wire on ANT (quarter wave, 433.92 MHz)
//   Solid state relays (Fotek SSR-40 DA): UP + -> D1, DOWN + -> D6, both - -> GND
//     (D1 and D6 stay low during boot, so the motor never twitches)
//   FLASH button (GPIO0) = learn, on-board LED (GPIO2) = status
//
// Why no decryption is needed
//   A KeeLoq frame is a 32-bit encrypted rolling part plus a 32-bit clear-text
//   part (28-bit serial + 4-bit button). The clear-text part is the same on
//   every press, so the bridge learns it once and matches it afterwards.
//
// Serial monitor at 115200 baud, line ending "Newline". Type "help".
// Wi-Fi web page: copy secrets.example.h to secrets.h, fill it in, reflash,
// then open http://smilo-bridge.local/ (or the IP printed at boot).
#include <Arduino.h>
#include <EEPROM.h>
#include <ESP8266WiFi.h>
#include <flash_hal.h>

#include "door_ctl.h"
#include "keeloq_decoder.h"
#include "pos_log.h"

#if __has_include("secrets.h")
#include "secrets.h"
#endif
#if defined(WIFI_SSID) && defined(WIFI_PASS)
#define HAVE_WIFI 1
#include <ESP8266HTTPUpdateServer.h>
#include <ESP8266WebServer.h>
#include <ESP8266mDNS.h>
#include "web_page.h"
#else
#define HAVE_WIFI 0
#endif
#ifndef BRIDGE_HOSTNAME
#define BRIDGE_HOSTNAME "smilo-bridge"
#endif
#ifndef WEB_USER
#define WEB_USER "admin"
#endif
#ifndef WEB_PASS
#define WEB_PASS ""
#endif
#if HAVE_WIFI && defined(MQTT_HOST)
#define HAVE_MQTT 1
#include <PubSubClient.h>
#else
#define HAVE_MQTT 0
#endif
#ifndef MQTT_PORT
#define MQTT_PORT 1883
#endif
#ifndef MQTT_USER
#define MQTT_USER ""
#endif
#ifndef MQTT_PASS
#define MQTT_PASS ""
#endif
#ifndef HA_PREFIX
#define HA_PREFIX "homeassistant"
#endif

// Build stamp: shown at boot, in /status and by "version", so you can see
// that an update (USB or OTA) actually took.
static const char BUILD[] = __DATE__ " " __TIME__;

// ------------------------------------------------------------------ log
// Everything printed goes to the serial port and into a ring buffer that the
// web page polls, so both show the same log.
constexpr uint16_t LOG_SIZE = 4096;
static char logRing[LOG_SIZE];
static uint32_t logTotal = 0;  // bytes ever written; the ring holds the last LOG_SIZE

class TeeLog : public Print {
 public:
  size_t write(uint8_t c) override {
    Serial.write(c);
    logRing[logTotal++ % LOG_SIZE] = (char)c;
    return 1;
  }
  size_t write(const uint8_t* buf, size_t n) override {
    Serial.write(buf, n);
    for (size_t i = 0; i < n; i++) logRing[logTotal++ % LOG_SIZE] = (char)buf[i];
    return n;
  }
};
static TeeLog Log;

// ---------------------------------------------------------------- settings
constexpr uint8_t PIN_RF = D2;
constexpr uint8_t PIN_RELAY[2] = {D1, D6};  // up, down
constexpr uint8_t PIN_LED = LED_BUILTIN;    // GPIO2, LOW = on
constexpr uint8_t PIN_BUTTON = 0;           // FLASH button, LOW = pressed

// false: outputs are HIGH = on, for DC-input solid state relays (Fotek
// SSR-40 DA: + to the pin, - to GND). Set it to true for the common blue
// relay boards, which switch ON when IN is LOW.
constexpr bool RELAY_ACTIVE_LOW = false;

constexpr uint8_t REMOTE_SLOTS = 4;         // learn 1..4
constexpr uint32_t RELEASE_MS = 400;        // no Smilo frames this long = key let go
constexpr uint32_t LEARN_WINDOW_MS = 15000;
constexpr bool REJECT_REPLAYS = true;       // refuse a Smilo rolling code seen before
constexpr uint32_t TRAVEL_MIN_MS = 3000;    // allowed open / close times
constexpr uint32_t TRAVEL_MAX_MS = 180000;

// ------------------------------------------------------------- ISR buffer
// Each entry: bit 15 = level of the pulse that just ended (1 = high),
// bits 0..14 = its length in microseconds (clamped to 32767).
constexpr uint16_t RB_SIZE = 1024;  // power of two
static volatile uint16_t rb[RB_SIZE];
static volatile uint16_t rbHead = 0;
static volatile uint16_t rbTail = 0;
static volatile uint32_t rbOverflows = 0;
static volatile uint32_t lastEdgeUs = 0;

void IRAM_ATTR onRfEdge() {
  const uint32_t now = micros();
  const uint32_t d = now - lastEdgeUs;
  lastEdgeUs = now;
  const bool nowHigh = digitalRead(PIN_RF);  // the pulse that ended had the other level
  const uint16_t v = (uint16_t)(d > 0x7FFF ? 0x7FFF : d) | (nowHigh ? 0 : 0x8000);
  const uint16_t next = (rbHead + 1) & (RB_SIZE - 1);
  if (next == rbTail) {
    rbOverflows++;
    return;
  }
  rb[rbHead] = v;
  rbHead = next;
}

// ---------------------------------------------------------------- storage
// Learned remotes and settings live in the EEPROM sector, which firmware
// updates don't touch.
constexpr uint32_t STORE_MAGIC = 0x534D4C33;  // "SML3"

struct Store {
  uint32_t magic;
  uint32_t remotes[REMOTE_SLOTS];  // slot N-1: button << 28 | serial, 0 = empty
  uint8_t behavior;                // DoorBehavior
  uint8_t pad;
  uint16_t holdGapMs;              // hold: release this long after the last Smilo frame
  uint32_t openMs;                 // full travel, closed -> open
  uint32_t closeMs;                // full travel, open -> closed
};

// The layout of the RF-transmitter firmware ("SML2"). Read once, so the
// update keeps the learned remotes.
struct StoreV2 {
  uint32_t magic;
  uint8_t count, codeValid[2], txTenths;
  struct { uint32_t fix; uint8_t remote, pad[3]; } keys[16];
  uint8_t codes[2][204];
  struct { uint32_t magic; uint8_t output, relay; uint16_t pulseMs, holdGapMs, maxRunS; } set;
};
static_assert(sizeof(StoreV2) == 556, "old EEPROM layout");
constexpr uint32_t STORE_V2_MAGIC = 0x534D4C32;     // "SML2"
constexpr uint32_t SETTINGS_V2_MAGIC = 0x53455431;  // "SET1"

static Store store;

static void defaultStore() {
  memset(&store, 0, sizeof(store));
  store.magic = STORE_MAGIC;
  store.behavior = DB_CYCLE;
  store.holdGapMs = 500;
  // Generous until measured: a run to an end must not stop before the
  // motor's limit switch, and running on against the limit is harmless.
  store.openMs = store.closeMs = 60000;
}

static void saveStore() {
  EEPROM.put(0, store);
  EEPROM.commit();
}

static uint32_t clampTravel(uint32_t ms) {
  return ms < TRAVEL_MIN_MS ? TRAVEL_MIN_MS : ms > TRAVEL_MAX_MS ? TRAVEL_MAX_MS : ms;
}

static void loadStore() {
  EEPROM.begin(sizeof(StoreV2));
  EEPROM.get(0, store);
  if (store.magic == STORE_MAGIC) {
    if (store.behavior != DB_HOLD && store.behavior != DB_CYCLE) store.behavior = DB_CYCLE;
    if (store.holdGapMs < 200 || store.holdGapMs > 3000) store.holdGapMs = 500;
    store.openMs = clampTravel(store.openMs);
    store.closeMs = clampTravel(store.closeMs);
    return;
  }
  StoreV2 old;
  EEPROM.get(0, old);
  defaultStore();
  if (old.magic == STORE_V2_MAGIC && old.count <= 16) {
    // Remote N = the first key that was learned as remote N.
    for (uint8_t slot = 1; slot <= REMOTE_SLOTS; slot++)
      for (uint8_t i = 0; i < old.count; i++)
        if (old.keys[i].remote == slot) {
          store.remotes[slot - 1] = old.keys[i].fix;
          break;
        }
    if (old.set.magic == SETTINGS_V2_MAGIC) {
      if (old.set.relay == 1) store.behavior = DB_HOLD;  // pulse and cycle become cycle
      if (old.set.holdGapMs >= 200 && old.set.holdGapMs <= 3000) store.holdGapMs = old.set.holdGapMs;
    }
    Log.println("STORE: upgraded from the RF-transmitter firmware, learned remotes kept");
  }
  saveStore();
}

static uint8_t findRemote(uint32_t fix) {
  for (uint8_t i = 0; i < REMOTE_SLOTS; i++)
    if (store.remotes[i] == fix) return i + 1;
  return 0;
}

static uint8_t remotesUsed() {
  uint8_t n = 0;
  for (uint8_t i = 0; i < REMOTE_SLOTS; i++) n += store.remotes[i] != 0;
  return n;
}

// ------------------------------------------------------ door position log
// The position is saved on every motor start and stop (pos_log.h), in two
// flash sectors at the start of the filesystem area; this sketch has no
// filesystem. A start record says "moving": if the power fails mid-move, the
// position is unknown after the reboot.
static PosLog posLog;

static bool flashRead(uint32_t a, uint32_t* d, size_t n) { return ESP.flashRead(a, d, n); }
static bool flashWrite(uint32_t a, const uint32_t* d, size_t n) { return ESP.flashWrite(a, d, n); }
static bool flashErase(uint32_t sector) { return ESP.flashEraseSector(sector); }

static void savePosition(int32_t pos, bool known, bool moving) {
  const uint8_t flags = (known ? PosLog::KNOWN : 0) | (moving ? PosLog::MOVING : 0);
  if (posLog.ok() && !posLog.save((uint16_t)pos, flags)) Log.println("POSITION: flash write failed");
}

// ------------------------------------------------------------------ state
static KeeloqDecoder decoder;
static DoorCtl door;

static uint8_t learnRemote = 0;  // slot being learned, 0 = not learning
static uint32_t learnUntil = 0;

static uint32_t ledFlashUntil = 0;

struct Press {
  uint32_t fix = 0;
  uint32_t hop = 0;
  uint32_t lastMs = 0;
  uint32_t token = 0;     // rolling code of the frame that started the press
  bool accepted = false;  // a learned remote, not a replay
} press;

// Smilo rolling codes already accepted (RAM only, cleared on reboot).
constexpr uint8_t SEEN_SIZE = 32;
static uint32_t seenFix[SEEN_SIZE];
static uint32_t seenHop[SEEN_SIZE];
static uint8_t seenNext = 0;

// Last pulses fed to the decoder, for the "raw" command (+ = high, - = low).
constexpr uint16_t HIST_SIZE = 200;
static int16_t hist[HIST_SIZE];
static uint16_t histPos = 0;
static bool rawArmed = false;

// "sniff": receiver health check. Counts what the receiver outputs once per
// second, and dumps the first remote-like burst it sees.
static uint32_t sniffUntil = 0;
static uint32_t sniffNextReport = 0;
static uint32_t snEdges, snNoise, snShort, snMid, snLong, snGap, snBursts;
static uint16_t snRun = 0;     // consecutive pulses in remote-like range
static int16_t snDumpIn = -1;  // pulses left before dumping (-1 = idle)
static bool snDumped = false;
static uint32_t snTotalEdges = 0;

// ------------------------------------------------------------------ door
static bool posSavePending = false;  // the motor started or stopped: save the position
static bool posSaveMoving = false;

static void settingsChanged(bool entitiesChanged);  // tells Home Assistant (MQTT section)

static void relayWrite(uint8_t idx, bool on) {
  digitalWrite(PIN_RELAY[idx], (on != RELAY_ACTIVE_LOW) ? HIGH : LOW);
}

// Advance the door controller and drive the relay pins. Call after every
// door command, and from loop(). The position is saved after the pins are
// set, so a slow flash write never delays the motor.
static void updateDoor() {
  door.update(millis());
  relayWrite(0, door.relays.upOn());
  relayWrite(1, door.relays.downOn());
  if (posSavePending) {
    posSavePending = false;
    savePosition(door.position(millis()), door.known(), posSaveMoving);
  }
}

static void printPosition() {
  if (door.known())
    Log.printf("  door: %s, %u%%\n", doorStateName(door.state()), door.percent(millis()));
  else
    Log.printf("  door: %s, position unknown (open or close it fully once)\n", doorStateName(door.state()));
}

static void onRelayChange(RelayDir on, const char* why) {
  if (on != DIR_NONE) Log.printf("  relay %s ON (%s)\n", dirName(on), why);
  else Log.printf("  relay OFF (%s)\n", why);
}

static void onDoorMotion(bool moving) {
  posSavePending = true;
  posSaveMoving = moving;
  if (!moving) {
    printPosition();
    if (door.relays.active() != DIR_NONE) Log.println("  relay stays on a while longer, in case the motor is slow");
    settingsChanged(false);
  }
}

static void applySettings() {
  door.behavior = (DoorBehavior)store.behavior;
  door.openMs = store.openMs;
  door.closeMs = store.closeMs;
  door.relays.holdGapMs = store.holdGapMs;
}

static const char* behaviorName() { return store.behavior == DB_HOLD ? "Hold" : "Cycle"; }

// What the next remote press will do.
static const char* nextAction() {
  if (door.moving()) return "stop";
  return door.nextDir() == DIR_UP ? "open" : "close";
}

static void doorOpen() {
  door.open(millis());
  updateDoor();
}

static void doorClose() {
  door.close(millis());
  updateDoor();
}

static void doorStop() {
  door.stop(millis());
  updateDoor();
}

static void doorGoTo(int percent) {
  if (!door.goTo(percent * 100, millis())) Log.println("  position unknown: open or close the door fully once first");
  updateDoor();
}

// The 'door' command: one step of open, stop, close, stop ... like a remote
// in cycle mode, whatever the behavior setting.
static DoorAction doorStep() {
  DoorAction a;
  if (door.moving()) {
    door.stop(millis());
    a = DA_STOP;
  } else {
    const bool up = door.nextDir() == DIR_UP;
    door.goTo(up ? DoorCtl::OPEN : 0, millis());
    a = up ? DA_OPEN : DA_CLOSE;
  }
  updateDoor();
  return a;
}

// Tell the bridge where the door is now, without moving it.
static void doorSetPosition(int percent) {
  if (door.relays.active() != DIR_NONE) {
    Log.println("  stop the door first");
    return;
  }
  door.restore(percent * 100, true);
  savePosition(percent * 100, true, false);
  printPosition();
  settingsChanged(false);
}

static void setBehavior(DoorBehavior b) {
  if (b != store.behavior) {
    store.behavior = b;
    doorStop();
    applySettings();
    saveStore();
    settingsChanged(false);
  }
  Log.printf("remote button: %s\n", behaviorName());
}

// Travel times in tenths of a second, as text ("24.5").
static void fmtSec(char* buf, size_t n, uint32_t ms) {
  snprintf(buf, n, "%lu.%lu", (unsigned long)(ms / 1000), (unsigned long)(ms % 1000 / 100));
}

static void setTravel(bool opening, uint32_t ms) {
  if (door.relays.active() != DIR_NONE) doorStop();  // a run assumes one speed
  (opening ? store.openMs : store.closeMs) = clampTravel(ms);
  applySettings();
  saveStore();
  settingsChanged(false);
}

// ------------------------------------------------------------ smilo logic
static bool hopSeen(uint32_t fix, uint32_t hop) {
  for (uint8_t i = 0; i < SEEN_SIZE; i++)
    if (seenFix[i] == fix && seenHop[i] == hop) return true;
  return false;
}

static void rememberHop(uint32_t fix, uint32_t hop) {
  if (hopSeen(fix, hop)) return;
  seenFix[seenNext] = fix;
  seenHop[seenNext] = hop;
  seenNext = (seenNext + 1) % SEEN_SIZE;
}

static void stopModes() {
  learnRemote = 0;
  sniffUntil = 0;
}

static void startLearn(uint8_t slot) {
  stopModes();
  learnRemote = slot;
  learnUntil = millis() + LEARN_WINDOW_MS;
  Log.printf("LEARN: press the Smilo button for remote %u (15 s)\n", slot);
}

static void learnKey(uint32_t fix, uint8_t slot) {
  for (uint8_t i = 0; i < REMOTE_SLOTS; i++)
    if (store.remotes[i] == fix) store.remotes[i] = 0;  // one slot per button
  store.remotes[slot - 1] = fix;
  saveStore();
  Log.printf("LEARN: remote %u = serial %07lX button %X\n", slot, (unsigned long)(fix & 0x0FFFFFFF),
             (unsigned)(fix >> 28));
  learnRemote = 0;
  ledFlashUntil = millis() + 1500;
}

static void publishEvent(uint8_t remote, const char* action);  // MQTT section

static void onSmiloFrame(const KeeloqFrame& f) {
  const uint32_t now = millis();
  // A held key repeats its frame every ~100 ms; that is one press. The same
  // rolling code arriving again (after frames lost to weak reception) is
  // also the same press, however long the gap. In hold mode the window is
  // the hold gap, so short dropouts never count as a new press (which would
  // stop or reverse the door).
  const uint32_t window = store.behavior == DB_HOLD ? store.holdGapMs : RELEASE_MS;
  const bool repeat = (f.fix == press.fix) && (now - press.lastMs < window || f.hop == press.hop);
  press.fix = f.fix;
  press.hop = f.hop;
  press.lastMs = now;
  if (repeat) {
    rememberHop(f.fix, f.hop);
    if (press.accepted) {  // hold: keep the motor running (and restart it after a long dropout)
      door.keepAlive(now, press.token);
      updateDoor();
    }
    return;
  }
  press.accepted = false;
  press.token = f.hop;

  ledFlashUntil = now + 60;
  Log.printf("smilo  serial=%07lX button=%X  hop=%08lX  te=%uus skew=%+dus bits=%u\n",
             (unsigned long)f.serial(), (unsigned)f.button(), (unsigned long)f.hop, (unsigned)f.te,
             (int)f.skew, (unsigned)f.bits);

  if (learnRemote) {
    learnKey(f.fix, learnRemote);
    rememberHop(f.fix, f.hop);
    return;
  }
  const uint8_t remote = findRemote(f.fix);
  if (!remote) {
    Log.println("  unknown remote ('learn 1' .. 'learn 4', or press FLASH)");
    return;
  }
  if (REJECT_REPLAYS && hopSeen(f.fix, f.hop)) {
    Log.println("  REJECTED: this rolling code was already used (replay?)");
    return;
  }
  rememberHop(f.fix, f.hop);
  press.accepted = true;
  const DoorAction a = door.press(now, press.token);
  updateDoor();
  Log.printf("  remote %u: %s\n", remote, doorActionName(a));
  publishEvent(remote, doorActionName(a));
}

// ------------------------------------------------------------- RF drain
static void dumpHistory() {
  Log.println("RAW pulses, oldest first (+high / -low, microseconds):");
  for (uint16_t i = 0; i < HIST_SIZE; i++) {
    const int16_t v = hist[(histPos + i) % HIST_SIZE];
    if (v == 0) continue;
    Log.printf("%+d ", v);
    if (i % 16 == 15) Log.println();
  }
  Log.println();
}

static void startSniff(uint32_t seconds) {
  stopModes();
  sniffUntil = millis() + seconds * 1000;
  sniffNextReport = millis() + 1000;
  snEdges = snNoise = snShort = snMid = snLong = snGap = snBursts = 0;
  snRun = 0;
  snDumpIn = -1;
  snDumped = false;
  snTotalEdges = 0;
  Log.printf("SNIFF: %lu s. Watch the idle numbers, then hold a remote button near the receiver.\n",
             (unsigned long)seconds);
  Log.println("  A held remote changes the mix: noise (<80us) drops, one or two columns jump.");
  Log.println("  edges/s    <80us  80-250  250-600  600-1500  gaps>3ms  bursts  DATA");
}

static void sniffPulse(uint16_t us) {
  snEdges++;
  snTotalEdges++;
  if (us < 80) snNoise++;
  else if (us < 250) snShort++;
  else if (us < 600) snMid++;
  else if (us < 1500) snLong++;
  else if (us > 3000) snGap++;

  // A remote sends long runs of 100-1600 us pulses; idle receiver noise
  // rarely keeps that up for 32 pulses in a row.
  if (us >= 100 && us <= 1600) {
    if (++snRun == 32) {
      snBursts++;
      if (!snDumped && snDumpIn < 0) snDumpIn = 120;  // let the burst fill the history
    }
  } else {
    snRun = 0;
  }
  if (snDumpIn > 0 && --snDumpIn == 0) {
    Log.println("SNIFF: first remote-like burst:");
    dumpHistory();
    snDumped = true;
    snDumpIn = -1;
  }
}

static void updateSniff() {
  if (!sniffUntil) return;
  const uint32_t now = millis();
  if ((int32_t)(now - sniffNextReport) >= 0) {
    sniffNextReport += 1000;
    Log.printf("  %7lu  %7lu  %6lu  %7lu  %8lu  %8lu  %6lu  %s\n", (unsigned long)snEdges,
               (unsigned long)snNoise, (unsigned long)snShort, (unsigned long)snMid,
               (unsigned long)snLong, (unsigned long)snGap, (unsigned long)snBursts,
               digitalRead(PIN_RF) ? "HIGH" : "low");
    snEdges = snNoise = snShort = snMid = snLong = snGap = snBursts = 0;
  }
  if ((int32_t)(now - sniffUntil) >= 0) {
    sniffUntil = 0;
    if (snTotalEdges == 0) {
      Log.println("SNIFF: receiver DATA never changed. Check VCC->3V3, GND->GND, DATA->D2.");
    } else if (!snDumped) {
      Log.println("SNIFF: receiver is alive (noise seen) but no remote burst was detected.");
      Log.println("  Hold the remote closer (a few cm without an antenna) and press longer.");
    } else {
      Log.println("SNIFF: done. Paste the burst dump if Smilo frames still don't decode.");
    }
  }
}

static void drainRf() {
  static uint32_t lastFailures = 0;
  KeeloqFrame f;
  uint16_t budget = 512;
  while (rbTail != rbHead && budget--) {
    const uint16_t v = rb[rbTail];
    rbTail = (rbTail + 1) & (RB_SIZE - 1);
    const bool high = v & 0x8000;
    const uint16_t us = v & 0x7FFF;

    hist[histPos] = high ? (int16_t)us : -(int16_t)us;
    histPos = (histPos + 1) % HIST_SIZE;
    if (sniffUntil) sniffPulse(us);

    const bool got = decoder.feed(high, us, f);
    if (rawArmed && (got || (decoder.failures() != lastFailures && decoder.lastFailedBits() >= 4))) {
      if (!got) Log.printf("RAW: frame broke after %u bits\n", decoder.lastFailedBits());
      dumpHistory();
      rawArmed = false;
    }
    lastFailures = decoder.failures();
    if (got) onSmiloFrame(f);
  }
}

// --------------------------------------------------------------- button
// FLASH short press: learn the next remote slot (1st press = remote 1 ...
// 4th = remote 4, 5th = cancel). Long press (>= 1.5 s): cancel.
static void handleButton() {
  static bool lastDown = false;
  static uint32_t changedAt = 0;
  static uint32_t downAt = 0;
  const bool down = digitalRead(PIN_BUTTON) == LOW;
  if (down == lastDown || millis() - changedAt < 50) return;
  lastDown = down;
  changedAt = millis();
  if (down) {
    downAt = millis();
    return;
  }
  const bool longPress = millis() - downAt >= 1500;
  if (longPress || learnRemote == REMOTE_SLOTS) {
    if (learnRemote) {
      stopModes();
      Log.println("LEARN: cancelled");
    }
    return;
  }
  startLearn(learnRemote + 1);
}

// ----------------------------------------------------------- wifi + web
static void handleCommand(char* line);

static const char* modeName() {
  static char buf[20];
  if (learnRemote) snprintf(buf, sizeof(buf), "learning -> %u", learnRemote);
  else if (sniffUntil) snprintf(buf, sizeof(buf), "sniffing");
  else snprintf(buf, sizeof(buf), "idle");
  return buf;
}

#if HAVE_WIFI
static ESP8266WebServer web(80);
static ESP8266HTTPUpdateServer otaServer;
static bool otaActive = false;
static bool wifiUp = false;
static bool mdnsStarted = false;

static bool mqttUp();  // MQTT section

// The page can open the door, so it sits behind a login unless WEB_PASS is "".
static bool webAuth() {
  if (WEB_PASS[0] == 0) return true;
  if (web.authenticate(WEB_USER, WEB_PASS)) return true;
  web.requestAuthentication(BASIC_AUTH, "Smilo bridge");
  return false;
}

static void webRoot() {
  if (!webAuth()) return;
  web.send_P(200, "text/html", WEB_PAGE);
}

// POST /cmd  c=<any serial command>
static void webCmd() {
  if (!webAuth()) return;
  char buf[48];
  strncpy(buf, web.arg("c").c_str(), sizeof(buf) - 1);
  buf[sizeof(buf) - 1] = 0;
  Log.printf("> %s   (web)\n", buf);
  handleCommand(buf);
  web.send(200, "text/plain", "ok");
}

// GET /log?from=N  -> log text written since byte N; X-Next = where to resume
static void webLog() {
  if (!webAuth()) return;
  uint32_t from = strtoul(web.arg("from").c_str(), nullptr, 10);
  if (from > logTotal) from = 0;                               // board rebooted
  if (logTotal - from > LOG_SIZE) from = logTotal - LOG_SIZE;  // too old, overwritten
  String s;
  s.reserve(logTotal - from);
  for (uint32_t i = from; i < logTotal; i++) s += logRing[i % LOG_SIZE];
  web.sendHeader("X-Next", String(logTotal));
  web.sendHeader("Cache-Control", "no-store");
  web.send(200, "text/plain; charset=utf-8", s);
}

// MD5 of the running firmware image. It equals `md5 -q` of the .bin that was
// flashed, so flash.sh ota can verify an update (and skip a no-op one).
// Computed once: hashing the whole image takes a moment.
static const char* sketchMd5() {
  static String md5;
  if (!md5.length()) md5 = ESP.getSketchMD5();
  return md5.c_str();
}

static void webStatus() {
  if (!webAuth()) return;
  char keys[REMOTE_SLOTS][14];
  for (uint8_t i = 0; i < REMOTE_SLOTS; i++) {
    const uint32_t fix = store.remotes[i];
    if (fix) snprintf(keys[i], sizeof(keys[i]), "%07lX/%X", (unsigned long)(fix & 0x0FFFFFFF), (unsigned)(fix >> 28));
    else keys[i][0] = 0;
  }
  char ot[10], ct[10];
  fmtSec(ot, sizeof(ot), store.openMs);
  fmtSec(ct, sizeof(ct), store.closeMs);
  char json[700];
  snprintf(json, sizeof(json),
           "{\"ip\":\"%s\",\"rssi\":%d,\"up\":%lu,\"heap\":%u,\"build\":\"%s\",\"mqtt\":%s,"
           "\"md5\":\"%s\",\"mode\":\"%s\",\"learn\":%u,\"door\":\"%s\",\"pos\":%d,\"next\":\"%s\","
           "\"beh\":\"%s\",\"ot\":%s,\"ct\":%s,\"keys\":[\"%s\",\"%s\",\"%s\",\"%s\"]}",
           WiFi.localIP().toString().c_str(), WiFi.RSSI(), (unsigned long)(millis() / 1000),
           ESP.getFreeHeap(), BUILD, mqttUp() ? "true" : "false", sketchMd5(), modeName(), learnRemote,
           doorStateName(door.state()), door.known() ? (int)door.percent(millis()) : -1, nextAction(),
           store.behavior == DB_HOLD ? "hold" : "cycle", ot, ct, keys[0], keys[1], keys[2], keys[3]);
  web.sendHeader("Cache-Control", "no-store");
  web.send(200, "application/json", json);
}

static void startWifi() {
  WiFi.persistent(false);  // credentials come from secrets.h, don't wear the flash
  WiFi.mode(WIFI_STA);
  WiFi.hostname(BRIDGE_HOSTNAME);
  WiFi.setSleepMode(WIFI_NONE_SLEEP);  // snappier web page; we're on USB power
  WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  web.on("/", HTTP_GET, webRoot);
  web.on("/cmd", HTTP_POST, webCmd);
  web.on("/log", HTTP_GET, webLog);
  web.on("/status", HTTP_GET, webStatus);
  web.onNotFound([] { web.send(404, "text/plain", "not found"); });

  // OTA: POST a .bin to /update (./firmware/flash.sh ota, or the form at
  // GET /update). Same login as the page. Learned remotes and settings live
  // in the EEPROM sector and the position in the filesystem area; an update
  // touches neither.
  if (WEB_PASS[0]) otaServer.setup(&web, "/update", WEB_USER, WEB_PASS);
  else otaServer.setup(&web, "/update");
  Update.onStart([] {
    otaActive = true;
    stopModes();
    doorStop();  // the upload blocks the loop: nothing would stop the motor
    detachInterrupt(digitalPinToInterrupt(PIN_RF));  // quiet radio while flashing
    Log.println("OTA: receiving new firmware...");
  });
  Update.onProgress([](size_t done, size_t total) {
    static uint8_t lastTen = 255;
    const uint8_t ten = total ? (uint8_t)(done * 10 / total) : 0;
    if (ten != lastTen) {
      lastTen = ten;
      Log.printf("OTA: %u%%\n", ten * 10);
    }
  });
  Update.onEnd([] { Log.println("OTA: done, rebooting into the new firmware"); });
  Update.onError([](uint8_t e) {
    Log.printf("OTA: FAILED (Updater error %u), keeping the current firmware\n", e);
    otaActive = false;
    lastEdgeUs = micros();
    attachInterrupt(digitalPinToInterrupt(PIN_RF), onRfEdge, CHANGE);
  });
  web.begin();
  Log.printf("WIFI: connecting to \"%s\"...\n", WIFI_SSID);
}

static void updateWifi() {
  const bool up = WiFi.status() == WL_CONNECTED;
  if (up && !wifiUp) {
    if (!mdnsStarted && MDNS.begin(BRIDGE_HOSTNAME)) {
      MDNS.addService("http", "tcp", 80);
      mdnsStarted = true;
    }
    Log.printf("WIFI: connected (%d dBm). Open http://%s/  or  http://%s.local/\n", WiFi.RSSI(),
               WiFi.localIP().toString().c_str(), BRIDGE_HOSTNAME);
    Log.printf("OTA: ready at http://%s.local/update  (./firmware/flash.sh ota)\n", BRIDGE_HOSTNAME);
  } else if (!up && wifiUp) {
    Log.println("WIFI: connection lost, reconnecting...");
  }
  wifiUp = up;
  if (mdnsStarted) MDNS.update();
  web.handleClient();
}

static void printWifi() {
  if (WiFi.status() == WL_CONNECTED)
    Log.printf("WIFI: connected to \"%s\", %d dBm, http://%s/  http://%s.local/\n", WIFI_SSID,
               WiFi.RSSI(), WiFi.localIP().toString().c_str(), BRIDGE_HOSTNAME);
  else
    Log.printf("WIFI: not connected (status %d), trying \"%s\". The ESP8266 only sees 2.4 GHz networks.\n",
               (int)WiFi.status(), WIFI_SSID);
}
#else
static void startWifi() {
  // Radio fully off: steadier timing and less supply noise near the receiver.
  WiFi.mode(WIFI_OFF);
  WiFi.forceSleepBegin();
  Log.println("WIFI: off. Copy secrets.example.h to secrets.h and reflash to enable the web page.");
}
static void updateWifi() {}
static void printWifi() {
  Log.println("WIFI: off (no secrets.h). Copy secrets.example.h to secrets.h, fill it in, reflash.");
}
#endif

// ------------------------------------------------------- home assistant
// MQTT with Home Assistant discovery. Topics (base = BRIDGE_HOSTNAME):
//   <base>/status          online / offline (retained, last will)
//   <base>/door/state      open, closed, opening, closing, stopped, or None
//                          while the position is unknown (retained)
//   <base>/door/position   0..100 (retained; not sent while unknown)
//   <base>/state           JSON with settings + diagnostics (retained, every 60 s)
//   <base>/event           {"event_type":"remote_N","action":"open|close|stop"} per Smilo press
//   <base>/cmd/door        OPEN, CLOSE, STOP
//   <base>/cmd/position    0..100
//   <base>/cmd/...         behavior, open_time, close_time
#if HAVE_MQTT
static WiFiClient mqttNet;
static PubSubClient mqtt(mqttNet);
static char nodeId[24];  // unique per board: smilo_bridge_<chip id>
static uint32_t mqttNextTry = 0;
static uint32_t mqttBackoff = 2000;
static bool discoveryPending = true;
static bool statePending = true;
static bool doorPending = true;  // send the door state and position even if unchanged
static uint32_t nextStateMs = 0;
static int8_t sentState = -1;    // last door state and percent sent (-1 = unknown)
static int8_t sentPercent = -2;
static uint32_t sentAt = 0;

static bool mqttUp() { return mqtt.connected(); }

static void settingsChanged(bool entitiesChanged) {
  statePending = true;
  if (entitiesChanged) discoveryPending = true;
}

static String topic(const char* leaf) { return String(BRIDGE_HOSTNAME "/") + leaf; }

// Publish (fields != nullptr) or delete (nullptr) one entity's discovery config.
static void discover(const char* component, const char* object, const char* fields) {
  const String t = String(HA_PREFIX "/") + component + "/" + nodeId + "/" + object + "/config";
  if (!fields) {
    mqtt.publish(t.c_str(), "", true);
    return;
  }
  char dev[200];
  snprintf(dev, sizeof(dev),
           "\"dev\":{\"ids\":[\"%s\"],\"name\":\"Smilo bridge\",\"mf\":\"DIY\","
           "\"mdl\":\"NodeMCU ESP8266\",\"sw\":\"%s\",\"cu\":\"http://%s/\"}",
           nodeId, BUILD, WiFi.localIP().toString().c_str());
  String p;
  p.reserve(700);
  p += "{\"~\":\"" BRIDGE_HOSTNAME "\",\"uniq_id\":\"";
  p += nodeId;
  p += "_";
  p += object;
  p += "\",\"avty_t\":\"~/status\",";
  p += fields;
  p += ",";
  p += dev;
  p += "}";
  if (!mqtt.publish(t.c_str(), p.c_str(), true)) Log.printf("MQTT: discovery for %s too big?\n", object);
}

static void publishDiscovery() {
  // Entities of the RF-transmitter firmware: remove them from Home Assistant.
  static const char* const gone[][2] = {{"button", "door"},   {"button", "up"},
                                        {"button", "down"},   {"button", "stop"},
                                        {"select", "output_mode"}, {"number", "send_duration"}};
  for (const auto& g : gone) discover(g[0], g[1], nullptr);

  discover("cover", "door",
           "\"name\":\"Door\",\"dev_cla\":\"garage\",\"cmd_t\":\"~/cmd/door\","
           "\"stat_t\":\"~/door/state\",\"pos_t\":\"~/door/position\","
           "\"set_pos_t\":\"~/cmd/position\",\"opt\":false");
  discover("event", "remote",
           "\"name\":\"Remote\",\"stat_t\":\"~/event\",\"ic\":\"mdi:remote\","
           "\"event_types\":[\"remote_1\",\"remote_2\",\"remote_3\",\"remote_4\"]");
  discover("select", "relay_behavior",
           "\"name\":\"Remote button\",\"cmd_t\":\"~/cmd/behavior\",\"stat_t\":\"~/state\","
           "\"val_tpl\":\"{{ value_json.behavior }}\",\"options\":[\"Hold\",\"Cycle\"],"
           "\"ent_cat\":\"config\",\"ic\":\"mdi:gesture-tap-hold\"");
  discover("number", "open_time",
           "\"name\":\"Open time\",\"cmd_t\":\"~/cmd/open_time\",\"stat_t\":\"~/state\","
           "\"val_tpl\":\"{{ value_json.open_s }}\",\"min\":3,\"max\":180,\"step\":0.1,"
           "\"unit_of_meas\":\"s\",\"mode\":\"box\",\"ent_cat\":\"config\",\"ic\":\"mdi:timer-arrow-up-outline\"");
  discover("number", "close_time",
           "\"name\":\"Close time\",\"cmd_t\":\"~/cmd/close_time\",\"stat_t\":\"~/state\","
           "\"val_tpl\":\"{{ value_json.close_s }}\",\"min\":3,\"max\":180,\"step\":0.1,"
           "\"unit_of_meas\":\"s\",\"mode\":\"box\",\"ent_cat\":\"config\",\"ic\":\"mdi:timer-arrow-down-outline\"");
  discover("sensor", "rssi",
           "\"name\":\"Wi-Fi signal\",\"stat_t\":\"~/state\",\"val_tpl\":\"{{ value_json.rssi }}\","
           "\"unit_of_meas\":\"dBm\",\"dev_cla\":\"signal_strength\",\"stat_cla\":\"measurement\","
           "\"ent_cat\":\"diagnostic\"");
  discover("sensor", "uptime",
           "\"name\":\"Uptime\",\"stat_t\":\"~/state\",\"val_tpl\":\"{{ value_json.uptime }}\","
           "\"unit_of_meas\":\"s\",\"dev_cla\":\"duration\",\"ent_cat\":\"diagnostic\"");
  discover("sensor", "ip",
           "\"name\":\"IP address\",\"stat_t\":\"~/state\",\"val_tpl\":\"{{ value_json.ip }}\","
           "\"ent_cat\":\"diagnostic\",\"ic\":\"mdi:ip-network\"");
  discover("sensor", "build",
           "\"name\":\"Firmware\",\"stat_t\":\"~/state\",\"val_tpl\":\"{{ value_json.build }}\","
           "\"ent_cat\":\"diagnostic\",\"ic\":\"mdi:chip\"");
  Log.println("MQTT: Home Assistant entities sent (Door cover, Remote, settings)");
}

static void publishState() {
  char ot[10], ct[10], pos[6];
  fmtSec(ot, sizeof(ot), store.openMs);
  fmtSec(ct, sizeof(ct), store.closeMs);
  if (door.known()) snprintf(pos, sizeof(pos), "%u", door.percent(millis()));
  else strcpy(pos, "null");
  char buf[340];
  snprintf(buf, sizeof(buf),
           "{\"behavior\":\"%s\",\"open_s\":%s,\"close_s\":%s,\"door\":\"%s\",\"pos\":%s,"
           "\"next\":\"%s\",\"rssi\":%d,\"uptime\":%lu,\"ip\":\"%s\",\"build\":\"%s\"}",
           behaviorName(), ot, ct, doorStateName(door.state()), pos, nextAction(), WiFi.RSSI(),
           (unsigned long)(millis() / 1000), WiFi.localIP().toString().c_str(), BUILD);
  mqtt.publish(topic("state").c_str(), buf, true);
}

// The cover: state on every change, position on every percent while the
// door moves (at most once a second) and on stop.
static void publishDoor() {
  const uint32_t now = millis();
  const DoorState st = door.state();
  const int8_t pct = door.known() ? (int8_t)door.percent(now) : -1;
  const bool moving = st == DS_OPENING || st == DS_CLOSING;
  if (!doorPending) {
    if (st == sentState && pct == sentPercent) return;
    if (st == sentState && moving && now - sentAt < 1000) return;
  }
  doorPending = false;
  sentState = st;
  sentPercent = pct;
  sentAt = now;
  mqtt.publish(topic("door/state").c_str(), st == DS_UNKNOWN ? "None" : doorStateName(st), true);
  if (pct >= 0) {
    char b[5];
    snprintf(b, sizeof(b), "%d", pct);
    mqtt.publish(topic("door/position").c_str(), b, true);
  }
}

static void publishEvent(uint8_t remote, const char* action) {
  if (!mqtt.connected() || remote == 0) return;
  char buf[80];
  snprintf(buf, sizeof(buf), "{\"event_type\":\"remote_%u\",\"action\":\"%s\"}", remote, action);
  mqtt.publish(topic("event").c_str(), buf, false);
}

static void onMqttMessage(char* t, byte* payload, unsigned int len) {
  char msg[32];
  if (len > sizeof(msg) - 1) len = sizeof(msg) - 1;
  memcpy(msg, payload, len);
  msg[len] = 0;
  if (!strcmp(t, HA_PREFIX "/status")) {  // Home Assistant restarted: re-announce
    if (!strcmp(msg, "online")) discoveryPending = statePending = doorPending = true;
    return;
  }
  static const char pre[] = BRIDGE_HOSTNAME "/cmd/";
  if (strncmp(t, pre, sizeof(pre) - 1) != 0) return;
  const char* c = t + sizeof(pre) - 1;
  if (otaActive) return;
  Log.printf("> %s %s   (Home Assistant)\n", c, msg);
  if (!strcmp(c, "door")) {
    if (!strcmp(msg, "OPEN")) doorOpen();
    else if (!strcmp(msg, "CLOSE")) doorClose();
    else if (!strcmp(msg, "STOP")) doorStop();
  } else if (!strcmp(c, "position")) {
    const int v = atoi(msg);
    if (v >= 0 && v <= 100) doorGoTo(v);
    doorPending = true;  // HA moved its slider: send the real position back
  } else if (!strcmp(c, "behavior")) {
    if (!strcmp(msg, "Hold")) setBehavior(DB_HOLD);
    else if (!strcmp(msg, "Cycle")) setBehavior(DB_CYCLE);
  } else if (!strcmp(c, "open_time") || !strcmp(c, "close_time")) {
    const float s = atof(msg);
    if (s >= TRAVEL_MIN_MS / 1000.0f && s <= TRAVEL_MAX_MS / 1000.0f)
      setTravel(c[0] == 'o', (uint32_t)(s * 10 + 0.5f) * 100);
    statePending = true;  // echo the (possibly unchanged) value back to HA
  }
}

static void mqttSetup() {
  snprintf(nodeId, sizeof(nodeId), "smilo_bridge_%06x", ESP.getChipId());
  mqttNet.setTimeout(1500);  // a dead broker blocks connect() at most this long
  mqtt.setServer(MQTT_HOST, MQTT_PORT);
  mqtt.setCallback(onMqttMessage);
  mqtt.setBufferSize(1024);  // discovery configs are ~500 bytes
  mqtt.setKeepAlive(30);
  mqtt.setSocketTimeout(5);
  const size_t hl = strlen(MQTT_HOST);
  if (hl > 6 && !strcmp(MQTT_HOST + hl - 6, ".local"))
    Log.println("MQTT: warning, the ESP8266 can't resolve .local names; put the broker's IP in MQTT_HOST");
}

static void mqttLoop() {
  if (WiFi.status() != WL_CONNECTED) return;
  const uint32_t now = millis();
  if (!mqtt.connected()) {
    if ((int32_t)(now - mqttNextTry) < 0) return;
    // A blocking connect (up to 1.5 s) must not run while the door moves:
    // it would overshoot its target. Running on at an end is fine.
    if (door.moving()) return;
    const bool ok = mqtt.connect(nodeId, MQTT_USER[0] ? MQTT_USER : nullptr,
                                 MQTT_PASS[0] ? MQTT_PASS : nullptr, topic("status").c_str(), 1,
                                 true, "offline");
    if (!ok) {
      Log.printf("MQTT: can't connect to %s:%d (state %d), retry in %lu s\n", MQTT_HOST, MQTT_PORT,
                 mqtt.state(), (unsigned long)(mqttBackoff / 1000));
      mqttNextTry = now + mqttBackoff;
      mqttBackoff = mqttBackoff * 2 > 60000 ? 60000 : mqttBackoff * 2;
      return;
    }
    mqttBackoff = 2000;
    Log.printf("MQTT: connected to %s:%d as %s\n", MQTT_HOST, MQTT_PORT, nodeId);
    mqtt.publish(topic("status").c_str(), "online", true);
    mqtt.subscribe(topic("cmd/#").c_str());
    mqtt.subscribe(HA_PREFIX "/status");
    discoveryPending = statePending = doorPending = true;
  }
  mqtt.loop();
  if (discoveryPending) {
    discoveryPending = false;
    publishDiscovery();
  }
  publishDoor();
  if (statePending || (int32_t)(millis() - nextStateMs) >= 0) {
    statePending = false;
    nextStateMs = millis() + 60000;
    publishState();
  }
}

static void printMqtt() {
  Log.printf("MQTT: %s, broker %s:%d, topics %s/..., HA prefix %s\n",
             mqtt.connected() ? "connected" : "NOT connected", MQTT_HOST, MQTT_PORT,
             BRIDGE_HOSTNAME, HA_PREFIX);
}
#else
static bool mqttUp() { return false; }
static void settingsChanged(bool) {}
static void publishEvent(uint8_t, const char*) {}
static void mqttSetup() {}
static void mqttLoop() {}
static void printMqtt() {
  Log.println("MQTT: off. Add MQTT_HOST (and MQTT_USER / MQTT_PASS) to secrets.h for Home Assistant.");
}
#endif

// ---------------------------------------------------------------- serial
static void printHelp() {
  Log.println(F(
      "Door:\n"
      "  open | close | stop     move the door (also: up | down)\n"
      "  pos [0-100]             go to a position in percent (needs a known position)\n"
      "  door                    like a remote in cycle mode: open, stop, close, stop\n"
      "  setpos 0-100            tell the bridge where the door is now, without moving it\n"
      "  behavior [hold|cycle]   remote button: hold = runs while held, cycle = open/stop/close/stop\n"
      "  opentime [s]            full opening time in seconds, e.g. 24.5 (default 60)\n"
      "  closetime [s]           full closing time in seconds\n"
      "  holdgap [ms]            hold: release this long after the last Smilo frame (default 500)\n"
      "Smilo remotes (4 slots):\n"
      "  learn 1..4              the next Smilo button pressed becomes remote N\n"
      "  forget 1..4             empty a slot\n"
      "  clear                   empty all slots\n"
      "  list                    remotes, door and settings\n"
      "Diagnostics:\n"
      "  sniff [s]               receiver health check (default 15 s)\n"
      "  raw                     dump raw pulse timings of the next Smilo frame\n"
      "  stats                   decoder counters\n"
      "  wifi | mqtt             network status\n"
      "  version                 firmware build time"));
}

static void printSettings() {
  char ot[10], ct[10];
  fmtSec(ot, sizeof(ot), store.openMs);
  fmtSec(ct, sizeof(ct), store.closeMs);
  Log.printf("remote button: %s | open %s s, close %s s | holdgap %u ms | next press: %s\n",
             behaviorName(), ot, ct, store.holdGapMs, nextAction());
}

// Parse an optional numeric setting: shows it when `arg` is missing, else
// checks the range and stores it.
static bool numArg(const char* arg, long lo, long hi, long& out, const char* name) {
  if (!arg) return false;
  const long v = atol(arg);
  if (v < lo || v > hi) {
    Log.printf("%s: use %ld..%ld\n", name, lo, hi);
    return false;
  }
  out = v;
  return true;
}

// The same for a travel time in seconds (with tenths), returned in ms.
static bool travelArg(const char* arg, uint32_t& ms, const char* name) {
  if (!arg) return false;
  const float s = atof(arg);
  if (!(s >= TRAVEL_MIN_MS / 1000.0f && s <= TRAVEL_MAX_MS / 1000.0f)) {
    Log.printf("%s: use %lu..%lu seconds\n", name, (unsigned long)(TRAVEL_MIN_MS / 1000),
               (unsigned long)(TRAVEL_MAX_MS / 1000));
    return false;
  }
  ms = (uint32_t)(s * 10 + 0.5f) * 100;
  return true;
}

static void handleCommand(char* line) {
  char* cmd = strtok(line, " \t");
  char* arg = strtok(nullptr, " \t");
  if (!cmd) return;
#if HAVE_WIFI
  if (otaActive) {
    Log.println("OTA update in progress, try again after the reboot");
    return;
  }
#endif
  char* end = nullptr;
  const long parsed = arg ? strtol(arg, &end, 10) : -1;
  const int n = (arg && end != arg && *end == 0) ? (int)parsed : -1;  // -1 = missing or not a number
  const bool slot = n >= 1 && n <= REMOTE_SLOTS;
  const bool percent = n >= 0 && n <= 100;
  long v;
  uint32_t ms;

  if (!strcmp(cmd, "help")) {
    printHelp();
  } else if (!strcmp(cmd, "open") || !strcmp(cmd, "up")) {
    doorOpen();
  } else if (!strcmp(cmd, "close") || !strcmp(cmd, "down")) {
    doorClose();
  } else if (!strcmp(cmd, "stop")) {
    doorStop();
  } else if (!strcmp(cmd, "pos")) {
    if (percent) doorGoTo(n);
    else if (arg) Log.println("pos: use 0..100");
    else printPosition();
  } else if (!strcmp(cmd, "door")) {
    Log.printf("  door: %s\n", doorActionName(doorStep()));
  } else if (!strcmp(cmd, "setpos")) {
    if (percent) doorSetPosition(n);
    else Log.println("setpos: use 0..100 (0 = closed, 100 = open)");
  } else if (!strcmp(cmd, "behavior") || !strcmp(cmd, "relaymode")) {
    if (arg && !strcmp(arg, "hold")) setBehavior(DB_HOLD);
    else if (arg && !strcmp(arg, "cycle")) setBehavior(DB_CYCLE);
    else Log.printf("remote button: %s  ('behavior hold' or 'behavior cycle')\n", behaviorName());
  } else if (!strcmp(cmd, "opentime") || !strcmp(cmd, "closetime")) {
    const bool opening = cmd[0] == 'o';
    if (travelArg(arg, ms, cmd)) setTravel(opening, ms);
    char s[10];
    fmtSec(s, sizeof(s), opening ? store.openMs : store.closeMs);
    Log.printf("%s: %s s\n", cmd, s);
  } else if (!strcmp(cmd, "holdgap")) {
    if (numArg(arg, 200, 3000, v, "holdgap")) {
      store.holdGapMs = v;
      applySettings();
      saveStore();
    }
    Log.printf("holdgap: %u ms\n", store.holdGapMs);
  } else if (!strcmp(cmd, "list")) {
    Log.println("Remotes:");
    for (uint8_t i = 0; i < REMOTE_SLOTS; i++) {
      const uint32_t fix = store.remotes[i];
      if (fix) Log.printf("  %u: serial %07lX button %X\n", i + 1, (unsigned long)(fix & 0x0FFFFFFF), (unsigned)(fix >> 28));
      else Log.printf("  %u: (empty)\n", i + 1);
    }
    printSettings();
    printPosition();
  } else if (!strcmp(cmd, "learn") && slot) {
    startLearn(n);
  } else if (!strcmp(cmd, "forget") && slot) {
    store.remotes[n - 1] = 0;
    saveStore();
    Log.printf("remote %d forgotten\n", n);
  } else if (!strcmp(cmd, "clear")) {
    memset(store.remotes, 0, sizeof(store.remotes));
    saveStore();
    Log.println("all remotes forgotten");
  } else if (!strcmp(cmd, "raw")) {
    rawArmed = true;
    Log.println("RAW: press a Smilo key...");
  } else if (!strcmp(cmd, "sniff")) {
    startSniff(n > 0 && n <= 120 ? n : 15);
  } else if (!strcmp(cmd, "version")) {
    Log.printf("build %s\n", BUILD);
  } else if (!strcmp(cmd, "wifi")) {
    printWifi();
  } else if (!strcmp(cmd, "mqtt")) {
    printMqtt();
  } else if (!strcmp(cmd, "stats")) {
    Log.printf("broken frames=%lu (last at %u bits)  isr overflows=%lu  free heap=%u\n",
               (unsigned long)decoder.failures(), decoder.lastFailedBits(),
               (unsigned long)rbOverflows, ESP.getFreeHeap());
  } else {
    Log.println("unknown command, type 'help'");
  }
}

static void handleSerial() {
  static char buf[48];
  static uint8_t len = 0;
  static uint8_t esc = 0;  // skipping an arrow-key escape sequence (ESC [ X)
  while (Serial.available()) {
    const char c = Serial.read();
    if (c == 0x1B) { esc = 2; continue; }
    if (esc) { esc--; continue; }
    // Accept CR, LF or CRLF line endings, whatever the terminal sends.
    if (c == '\r' || c == '\n') {
      if (len) {
        buf[len] = 0;
        handleCommand(buf);
        len = 0;
      }
    } else if (len < sizeof(buf) - 1) {
      buf[len++] = c;
    }
  }
}

// ------------------------------------------------------------- periodic
static void updateLed() {
  const uint32_t now = millis();
  bool on = (int32_t)(ledFlashUntil - now) > 0;
  if (learnRemote) {
    if ((int32_t)(now - learnUntil) >= 0) {
      learnRemote = 0;
      Log.println("LEARN: timed out");
    } else {
      // N short blinks per 1.8 s, N = remote being learned.
      const uint32_t t = now % 1800;
      on = t < learnRemote * 300u && (t % 300) < 150;
    }
  }
  digitalWrite(PIN_LED, on ? LOW : HIGH);
}

// ----------------------------------------------------------------- main
void setup() {
  for (uint8_t i = 0; i < 2; i++) {
    relayWrite(i, false);  // set the level before enabling the output
    pinMode(PIN_RELAY[i], OUTPUT);
  }
  pinMode(PIN_LED, OUTPUT);
  digitalWrite(PIN_LED, HIGH);
  pinMode(PIN_BUTTON, INPUT_PULLUP);
  pinMode(PIN_RF, INPUT);

  Serial.begin(115200);
  delay(100);
  Log.println(F("\n\nSmilo bridge ready. Press a Smilo key; type 'help'."));
  Log.printf("build %s\n", BUILD);
  loadStore();
  applySettings();
  door.relays.onChange = onRelayChange;
  door.onMotion = onDoorMotion;
  uint16_t pos;
  uint8_t flags;
  if (posLog.begin(PosFlash{flashRead, flashWrite, flashErase}, FS_PHYS_ADDR, FS_PHYS_SIZE, pos, flags)) {
    door.restore(pos, (flags & PosLog::KNOWN) && !(flags & PosLog::MOVING));
    if (flags & PosLog::MOVING) Log.println("door: the power went off while it moved");
  } else if (!posLog.ok()) {
    Log.println("door: no flash space to save the position (pick a flash size with FS)");
  }
  printPosition();
  Log.printf("remotes: %u of %u slots used | ", remotesUsed(), REMOTE_SLOTS);
  printSettings();
  startWifi();
  mqttSetup();

  attachInterrupt(digitalPinToInterrupt(PIN_RF), onRfEdge, CHANGE);
}

void loop() {
  drainRf();
  updateSniff();
  handleButton();
  handleSerial();
  updateDoor();
  updateLed();
  updateWifi();
  mqttLoop();
}
