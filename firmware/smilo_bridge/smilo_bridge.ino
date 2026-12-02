// Smilo bridge: Nice Smilo (KeeLoq) remotes -> NodeMCU -> door controller.
//
// Learned Smilo remotes (one button each, up to 4 remotes) all operate the
// same door. The output mode is chosen at run time ('mode rf|relay', the web
// page, or Home Assistant):
//   - RF: transmit the recorded Cuppon code (slot 1) through a WL102-341.
//     Slot 2 is kept for tests.
//   - Relay: two relays, up and down. Each press alternates up / down.
//     'relaymode pulse' = short press (600 ms); 'relaymode hold' = the relay
//     stays on while the Smilo button is held (with dropout tolerance, a
//     max run time, and an up/down interlock; see relay_ctl.h);
//     'relaymode cycle' = open, stop, close, stop ... like a garage opener
//     (a move latches for up to maxrun, then the next press moves again).
// Home Assistant: MQTT discovery when MQTT_HOST is set in secrets.h.
//
// Hardware
//   WL101-341 receiver:    VCC -> 3V3, GND -> GND, DATA -> D2
//   WL102-341 transmitter: VCC -> 3V3, GND -> GND, DATA -> D5
//   Antennas: 17.3 cm straight wire on each ANT pad (quarter wave, 433.92 MHz)
//   Relay UP -> D1, relay DOWN -> D6 (pins that stay quiet during boot)
//   FLASH button (GPIO0) = learn / capture, on-board LED (GPIO2) = status
//
// Why no decryption is needed
//   A KeeLoq frame is a 32-bit encrypted rolling part plus a 32-bit clear-text
//   part (28-bit serial + 4-bit button). The clear-text part is the same on
//   every press, so the bridge learns it once and matches it afterwards.
//   The Cuppon is fixed-code: its signal never changes, so it is recorded
//   once and replayed.
//
// Serial monitor at 115200 baud, line ending "Newline". Type "help".
// Wi-Fi web page: copy secrets.example.h to secrets.h, fill it in, reflash,
// then open http://smilo-bridge.local/ (or the IP printed at boot).
#include <Arduino.h>
#include <EEPROM.h>
#include <ESP8266WiFi.h>

#include "fixedcode.h"
#include "keeloq_decoder.h"
#include "relay_ctl.h"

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

// Output settings. Declared before any function: the Arduino builder puts
// its generated prototypes above the first function, and some take these.
enum OutputMode : uint8_t { OUT_RF = 0, OUT_RELAY = 1 };
enum RelayBehavior : uint8_t { RB_PULSE = 0, RB_HOLD = 1, RB_CYCLE = 2 };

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
constexpr uint8_t PIN_TX = D5;
constexpr uint8_t PIN_RELAY[2] = {D1, D6};
constexpr uint8_t PIN_LED = LED_BUILTIN;  // GPIO2, LOW = on
constexpr uint8_t PIN_BUTTON = 0;         // FLASH button, LOW = pressed

// Most blue relay boards switch ON when IN is LOW. If your relay clicks on at
// boot and stays on, set this to false.
constexpr bool RELAY_ACTIVE_LOW = true;
constexpr uint8_t MAX_REMOTE_NO = 4;        // learn 1..4

// A real remote transmits for as long as the button is held, and receivers
// often want several clean repeats. Each send keys the code for this long
// (change it at run time with 'txtime <ms>'; saved across reboots).
constexpr uint16_t TX_BURST_MS = 1000;
constexpr uint8_t SELFTEST_FRAMES = 10;    // fits the receiver ring buffer
constexpr uint32_t RELEASE_MS = 400;       // no Smilo frames this long = key let go
constexpr uint32_t LEARN_WINDOW_MS = 15000;
constexpr uint32_t CAPTURE_WINDOW_MS = 20000;
constexpr int CAPTURE_MIN_FRAMES = 3;      // identical repeats needed to accept a capture
constexpr bool REJECT_REPLAYS = true;      // refuse a Smilo rolling code seen before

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
constexpr uint32_t STORE_MAGIC = 0x534D4C32;  // "SML2"
constexpr uint8_t MAX_REMOTES = 16;

struct RemoteKey {
  uint32_t fix;    // button << 28 | serial
  uint8_t remote;  // remote number 1..4 (reported to Home Assistant)
  uint8_t pad[3];
};

// Run-time settings. Appended after the original Store fields, with their
// own magic, so upgrading keeps learned keys and recorded codes.
constexpr uint32_t SETTINGS_MAGIC = 0x53455431;  // "SET1"
struct Settings {
  uint32_t magic;
  uint8_t output;      // OutputMode
  uint8_t relay;       // RelayBehavior
  uint16_t pulseMs;    // relay pulse length
  uint16_t holdGapMs;  // hold: release this long after the last Smilo frame
  uint16_t maxRunS;    // hold / cycle runs, and Up/Down in those modes: hard limit
};

struct Store {
  uint32_t magic;
  uint8_t count;
  uint8_t codeValid[2];
  uint8_t txTenths;  // send burst in 0.1 s steps, 0 = TX_BURST_MS (was padding)
  RemoteKey keys[MAX_REMOTES];
  FixedCode codes[2];
  Settings set;
};

static Store store;
static Settings& set = store.set;

static void defaultSettings() {
  set.magic = SETTINGS_MAGIC;
  set.output = OUT_RF;
  set.relay = RB_PULSE;
  set.pulseMs = 600;
  set.holdGapMs = 500;
  set.maxRunS = 30;
}

static void saveStore() {
  EEPROM.put(0, store);
  EEPROM.commit();
}

static void loadStore() {
  EEPROM.begin(sizeof(Store));
  EEPROM.get(0, store);
  if (store.magic != STORE_MAGIC || store.count > MAX_REMOTES) {
    memset(&store, 0, sizeof(store));
    store.magic = STORE_MAGIC;
    defaultSettings();
    saveStore();
  } else if (set.magic != SETTINGS_MAGIC || set.output > OUT_RELAY || set.relay > RB_CYCLE) {
    defaultSettings();  // first boot after the upgrade: keys and codes stay
    saveStore();
  }
  for (uint8_t i = 0; i < store.count; i++)
    if (store.keys[i].remote < 1 || store.keys[i].remote > MAX_REMOTE_NO) store.keys[i].remote = 1;
}

static int findKey(uint32_t fix) {
  for (uint8_t i = 0; i < store.count; i++)
    if (store.keys[i].fix == fix) return i;
  return -1;
}

// ------------------------------------------------------------------ state
static KeeloqDecoder decoder;

static uint8_t learnRemote = 0;  // 0 = not learning
static uint32_t learnUntil = 0;

static uint8_t captureChan = 0;  // 0 = not capturing
static uint32_t captureUntil = 0;
static uint32_t captureLastTry = 0;
static uint16_t captureNew = 0;  // pulses since the last analysis attempt
static const char* captureErr = nullptr;
constexpr uint16_t CAP_SIZE = 1500;
static FcPulse capBuf[CAP_SIZE];
static uint16_t capLen = 0;

static RelayCtl relays;
static RelayDir nextDir = DIR_UP;     // relay mode: direction of the next door press
static RelayDir pressDir = DIR_NONE;  // direction chosen for the current Smilo press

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
static uint16_t snRun = 0;          // consecutive pulses in remote-like range
static int16_t snDumpIn = -1;       // pulses left before dumping (-1 = idle)
static bool snDumped = false;
static uint32_t snTotalEdges = 0;

// "rec": record raw pulses while a remote button is held, then dump them for
// offline analysis (and try to decode them on the spot).
static uint32_t recUntil = 0;

// ---------------------------------------------------------------- outputs
static void relayWrite(uint8_t idx, bool on) {
  digitalWrite(PIN_RELAY[idx], (on != RELAY_ACTIVE_LOW) ? HIGH : LOW);
}

// Advance the relay controller and drive the pins (index 0 = up, 1 = down).
// Called from loop() and between transmit frames.
static void updateRelays() {
  relays.update(millis());
  relayWrite(0, relays.upOn());
  relayWrite(1, relays.downOn());
}

static void settingsChanged(bool entitiesChanged);  // tells Home Assistant (MQTT section)

static void onRelayChange(RelayDir on, const char* why) {
  if (on != DIR_NONE) Log.printf("  relay %s ON (%s)\n", dirName(on), why);
  else Log.printf("  relay OFF (%s)\n", why);
  settingsChanged(false);
}

static void applySettings() {
  relays.pulseMs = set.pulseMs;
  relays.holdGapMs = set.holdGapMs;
  relays.maxRunMs = (uint32_t)set.maxRunS * 1000;
}

static const char* outputName() { return set.output == OUT_RELAY ? "Relays" : "RF transmitter"; }
static const char* relayName() {
  return set.relay == RB_HOLD ? "Hold" : set.relay == RB_CYCLE ? "Cycle" : "Pulse";
}
static bool latching() { return set.relay == RB_HOLD || set.relay == RB_CYCLE; }  // runs need Stop

// Bit-bang a code on the transmitter, `frames` times back to back. Blocking:
// ~20-40 ms per frame. Normally the receiver interrupt is paused so we don't
// decode ourselves; `listen` keeps it running for the loopback self-test.
static uint32_t txFrames(const FixedCode& fc, uint8_t frames, bool listen) {
  if (!listen) detachInterrupt(digitalPinToInterrupt(PIN_RF));
  const uint32_t t0 = micros();
  for (uint8_t rep = 0; rep < frames; rep++) {
    bool level = fc.flags & 1;
    uint32_t t = micros();
    for (uint8_t k = 0; k < fc.count; k++) {
      digitalWrite(PIN_TX, level ? HIGH : LOW);
      t += (uint32_t)fc.units[k] * fc.base_us;  // absolute timeline: no drift
      while ((int32_t)(micros() - t) < 0) {
      }
      level = !level;
    }
    digitalWrite(PIN_TX, LOW);
    updateRelays();  // a relay pulse may end mid-burst
    yield();         // keep the watchdog and Wi-Fi happy between frames
  }
  digitalWrite(PIN_TX, LOW);
  const uint32_t took = (micros() - t0) / 1000;
  if (!listen) {
    lastEdgeUs = micros();
    attachInterrupt(digitalPinToInterrupt(PIN_RF), onRfEdge, CHANGE);
  }
  return took;
}

static uint32_t txBurstMs() { return store.txTenths ? store.txTenths * 100u : TX_BURST_MS; }

// Frames needed to fill `ms` with this code (at least 3, at most 255).
static uint8_t framesFor(const FixedCode& fc, uint32_t ms) {
  uint32_t frameUs = 0;
  for (uint8_t k = 0; k < fc.count; k++) frameUs += (uint32_t)fc.units[k] * fc.base_us;
  if (frameUs == 0) return 3;
  const uint32_t n = (ms * 1000 + frameUs - 1) / frameUs;
  return n < 3 ? 3 : n > 255 ? 255 : (uint8_t)n;
}

// frames = 0 sends a burst of txBurstMs().
static void transmitCode(uint8_t chan, uint8_t frames = 0) {
  const FixedCode& fc = store.codes[chan - 1];
  if (frames == 0) frames = framesFor(fc, txBurstMs());
  const uint32_t took = txFrames(fc, frames, false);
  Log.printf("  -> sent code %u x%u (%lu ms)\n", chan, frames, (unsigned long)took);
}

static void printUnits(const char* label, const FixedCode& fc) {
  Log.printf("  %s base=%uus units:", label, fc.base_us);
  for (uint8_t k = 0; k < fc.count; k++) {
    if (k == fc.count - 1) Log.print(" | gap");
    Log.printf(" %u", fc.units[k]);
  }
  Log.println();
}

// "selftest N": transmit code N with the receiver listening, decode what the
// receiver heard, and compare it with what we meant to send. Proves the
// WL102 is wired, powered and keying correctly, and that our timing survives
// a real RF hop. (It can't prove range: the two modules sit side by side.)
static void loopbackTest(uint8_t chan, uint8_t frames) {
  const FixedCode& want = store.codes[chan - 1];
  noInterrupts();
  rbTail = rbHead;  // discard noise received so far
  interrupts();
  const uint32_t ovf0 = rbOverflows;
  const uint32_t took = txFrames(want, frames, true);
  delay(15);  // let the final gap register as a pulse

  noInterrupts();
  const uint16_t head = rbHead;
  interrupts();
  uint16_t n = 0;
  while (rbTail != head && n < CAP_SIZE) {
    const uint16_t v = rb[rbTail];
    rbTail = (rbTail + 1) & (RB_SIZE - 1);
    capBuf[n++] = {(v & 0x8000) != 0, (uint16_t)(v & 0x7FFF)};
  }
  rbTail = head;
  const uint32_t ovf = rbOverflows - ovf0;

  Log.printf("SELFTEST %u: sent %u frames in %lu ms, receiver saw %u pulses%s\n", chan, frames,
             (unsigned long)took, n, ovf ? " (buffer overflowed)" : "");
  FixedCode got;
  FcResult res{};
  const char* err = nullptr;
  if (n < 20) {
    Log.println("  FAIL: the receiver heard (almost) nothing.");
    Log.println("  Check WL102: + -> 3V3, - -> GND, DAT -> D5, EN -> 3V3. Is it the transmitter (the smaller board)?");
    return;
  }
  if (!fc_analyze(capBuf, n, got, &err, &res)) {
    Log.printf("  FAIL: pulses don't repeat cleanly (%s).\n", err ? err : "?");
    Log.println("  Move the modules 20-50 cm apart (a receiver right next to a transmitter can saturate),");
    Log.println("  or try 'selftest N 20'. Raw pulses as received:");
    for (uint16_t i = 0; i < n && i < 120; i++)
      Log.printf("%+d%s", capBuf[i].high ? (int)capBuf[i].us : -(int)capBuf[i].us,
                 i % 16 == 15 ? "\n" : " ");
    Log.println();
    return;
  }
  if (fc_same_code(want, got)) {
    Log.printf("  PASS: the receiver decoded the same code from %d frames (skew %+dus).\n",
               res.frames, res.skew);
    Log.println("  The transmitter works. If the target still doesn't react: antenna, distance, more frames.");
  } else {
    Log.printf("  MISMATCH: decoded %d frames, but they differ from the stored code.\n", res.frames);
    printUnits("sent ", want);
    printUnits("heard", got);
  }
}

// Relay mode: move `d`. A held Smilo button holds; everything else (HA, web,
// serial) pulses, or in hold mode runs for the max run time (Stop cuts it).
static void moveRelay(RelayDir d, bool smiloHold, uint32_t token) {
  const uint32_t now = millis();
  if (set.relay == RB_PULSE) relays.pulse(d, now);
  else if (smiloHold) relays.hold(d, now, token);
  else relays.run(d, now);
  nextDir = dirOpposite(d);
  updateRelays();
}

// The door action: what a learned Smilo press does. Returns the action name
// reported to Home Assistant ("transmit", "up", "down" or "none").
static const char* doorPress(bool smiloHold, uint32_t token) {
  ledFlashUntil = millis() + 300;
  if (set.output == OUT_RF) {
    if (!store.codeValid[0]) {
      Log.println("  (no Cuppon code recorded: 'capture 1')");
      return "none";
    }
    transmitCode(1);
    return "transmit";
  }
  if (set.relay == RB_CYCLE) {  // open, stop, close, stop ...
    const CycleAction a = cyclePress(relays, nextDir, millis());
    pressDir = a == CYCLE_UP ? DIR_UP : a == CYCLE_DOWN ? DIR_DOWN : DIR_NONE;
    updateRelays();
    return cycleActionName(a);
  }
  pressDir = nextDir;
  moveRelay(pressDir, smiloHold, token);
  return dirName(pressDir);
}

// What the next door press will do, for the web page and Home Assistant.
static const char* nextAction() {
  if (set.output == OUT_RF) return "transmit";
  if (set.relay == RB_CYCLE && relays.active() != DIR_NONE) return "stop";
  return dirName(nextDir);
}

// Up / Down from HA, the web page or serial.
static void relayCommand(RelayDir d) {
  if (set.output != OUT_RELAY) {
    Log.println("  relay mode is off ('mode relay' to enable)");
    return;
  }
  moveRelay(d, false, 0);
}

static void stopRelays() {
  relays.stop(millis());
  updateRelays();
}

static void setOutput(OutputMode m) {
  if (m != set.output) {
    set.output = m;
    stopRelays();
    saveStore();
    settingsChanged(true);
  }
  Log.printf("output: %s\n", outputName());
}

static void setRelayBehavior(RelayBehavior b) {
  if (b != set.relay) {
    set.relay = b;
    stopRelays();
    saveStore();
    settingsChanged(true);
  }
  Log.printf("relay behavior: %s\n", relayName());
}

static void setTxTime(uint32_t ms) {
  store.txTenths = (uint8_t)((ms + 50) / 100);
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
  captureChan = 0;
  sniffUntil = 0;
  recUntil = 0;
}

static void startLearn(uint8_t remote) {
  stopModes();
  learnRemote = remote;
  learnUntil = millis() + LEARN_WINDOW_MS;
  Log.printf("LEARN: press the button of Smilo remote %u (15 s)\n", remote);
}

static void learnKey(uint32_t fix, uint8_t remote) {
  int idx = findKey(fix);
  if (idx < 0) {
    if (store.count >= MAX_REMOTES) {
      Log.println("LEARN: memory full, use 'forget' or 'clear' first");
      learnRemote = 0;
      return;
    }
    idx = store.count++;
    store.keys[idx].fix = fix;
  }
  store.keys[idx].remote = remote;
  saveStore();
  Log.printf("LEARN: stored key #%d  serial=%07lX button=%X as remote %u\n", idx,
                (unsigned long)(fix & 0x0FFFFFFF), (unsigned)(fix >> 28), remote);
  learnRemote = 0;
  ledFlashUntil = millis() + 1500;
}

static void publishEvent(uint8_t remote, const char* action);  // MQTT section

static bool holdMode() { return set.output == OUT_RELAY && set.relay == RB_HOLD; }

static void onSmiloFrame(const KeeloqFrame& f) {
  const uint32_t now = millis();
  // A held key repeats its frame every ~100 ms; that is one press. The same
  // rolling code arriving again (after frames lost to weak reception) is
  // also the same press, however long the gap. In hold mode the window is
  // the hold gap, so short dropouts never count as a new press (which would
  // flip the direction).
  const uint32_t window = holdMode() ? set.holdGapMs : RELEASE_MS;
  const bool repeat = (f.fix == press.fix) && (now - press.lastMs < window || f.hop == press.hop);
  press.fix = f.fix;
  press.hop = f.hop;
  press.lastMs = now;
  if (repeat) {
    rememberHop(f.fix, f.hop);
    // Keep a held relay on (and restart it after a long dropout).
    if (press.accepted && holdMode()) {
      relays.hold(pressDir, now, press.token);
      updateRelays();
    }
    return;
  }
  press.accepted = false;
  press.token = f.hop;

  ledFlashUntil = now + 60;
  Log.printf("smilo  serial=%07lX button=%X  hop=%08lX  te=%uus skew=%+dus bits=%u\n",
                (unsigned long)f.serial(), (unsigned)f.button(), (unsigned long)f.hop,
                (unsigned)f.te, (int)f.skew, (unsigned)f.bits);

  if (captureChan) {
    Log.println("  CAPTURE: that's the Smilo (rolling code). Hold the CUPPON remote button.");
    capLen = 0;
    return;
  }
  if (learnRemote) {
    learnKey(f.fix, learnRemote);
    rememberHop(f.fix, f.hop);
    return;
  }

  const int idx = findKey(f.fix);
  if (idx < 0) {
    Log.println("  unknown remote ('learn 1' / 'learn 2', or press FLASH)");
    return;
  }
  if (REJECT_REPLAYS && hopSeen(f.fix, f.hop)) {
    Log.println("  REJECTED: this rolling code was already used (replay?)");
    return;
  }
  rememberHop(f.fix, f.hop);
  press.accepted = true;
  const uint8_t remote = store.keys[idx].remote;
  Log.printf("  remote %u\n", remote);
  const char* action = doorPress(holdMode(), press.token);
  publishEvent(remote, action);
  // A transmission blocks and pauses the receiver; count that time as
  // "still pressed" so a held key doesn't re-trigger when frames resume.
  press.lastMs = millis();
}

// ---------------------------------------------------------- capture logic
static void printCode(uint8_t chan) {
  if (!store.codeValid[chan - 1]) {
    Log.printf("  code %u: (none)\n", chan);
    return;
  }
  const FixedCode& fc = store.codes[chan - 1];
  uint32_t frameUs = 0;
  for (uint8_t k = 0; k < fc.count; k++) frameUs += (uint32_t)fc.units[k] * fc.base_us;
  Log.printf("  code %u: base=%uus pulses=%u frame=%lums", chan, fc.base_us, fc.count,
                (unsigned long)(frameUs / 1000));
  uint32_t bits;
  FcStyle style;
  const int nb = fc_guess_bits(fc, bits, &style);
  if (nb > 0)
    Log.printf("  %s %d bits = %0*lX",
               style == FC_STYLE_LOW_FIRST ? "low-first (HT6P20-style)" : "EV1527/PT2262-style", nb,
               (nb + 3) / 4, (unsigned long)bits);
  else
    Log.print("  (unrecognised layout; replay doesn't need it)");
  Log.println();
  printUnits("     ", fc);
}

static void startCapture(uint8_t chan) {
  stopModes();
  captureChan = chan;
  captureUntil = millis() + CAPTURE_WINDOW_MS;
  captureLastTry = millis();
  captureNew = 0;
  capLen = 0;
  captureErr = nullptr;
  Log.printf(
      "CAPTURE: press and HOLD the remote button for slot %u near the bridge (20 s)\n",
      chan);
}

static void capturePulse(bool high, uint16_t us) {
  if (capLen == CAP_SIZE) {
    // Keep the newest half: the remote's frames are at the end.
    memmove(capBuf, capBuf + CAP_SIZE / 2, sizeof(FcPulse) * (CAP_SIZE / 2));
    capLen = CAP_SIZE / 2;
  }
  capBuf[capLen++] = {high, us};
  if (captureNew < 0xFFFF) captureNew++;
}

static void updateCapture() {
  if (!captureChan) return;
  const uint32_t now = millis();
  if ((int32_t)(now - captureUntil) >= 0) {
    Log.printf("CAPTURE: timed out (%s)\n", captureErr ? captureErr : "no signal");
    Log.println("  To see what the receiver hears, type 'rec' and hold the remote button until the dump.");
    captureChan = 0;
    return;
  }
  if (now - captureLastTry < 400 || captureNew < 100) return;
  captureLastTry = now;
  captureNew = 0;

  FixedCode fc;
  FcResult res{};
  if (!fc_analyze(capBuf, capLen, fc, &captureErr, &res) || res.frames < CAPTURE_MIN_FRAMES) {
    if (!captureErr) captureErr = "not enough identical repeats yet";
    return;
  }
  const uint8_t chan = captureChan;
  store.codes[chan - 1] = fc;
  store.codeValid[chan - 1] = 1;
  saveStore();
  captureChan = 0;
  ledFlashUntil = now + 1500;
  Log.printf("CAPTURE: recorded slot %u from %d identical frames (receiver skew %+dus)\n",
                chan, res.frames, res.skew);
  printCode(chan);
  Log.printf("  try it: 'send %u'\n", chan);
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

static void startRec(uint32_t seconds) {
  stopModes();
  capLen = 0;
  recUntil = millis() + seconds * 1000;
  Log.printf("REC: press and HOLD the remote button now. Keep holding until the dump (%lu s).\n",
             (unsigned long)seconds);
}

static void updateRec() {
  if (!recUntil || (int32_t)(millis() - recUntil) < 0) return;
  recUntil = 0;

  // Pulse-width mix of the newest 400 pulses (what you held at the end).
  const uint16_t show = capLen < 400 ? capLen : 400;
  const FcPulse* tail = capBuf + (capLen - show);
  uint16_t b[6] = {0, 0, 0, 0, 0, 0};  // <80, 80-250, 250-600, 600-1500, 1.5-3ms, >3ms
  for (uint16_t i = 0; i < show; i++) {
    const uint16_t w = tail[i].us;
    b[w < 80 ? 0 : w < 250 ? 1 : w < 600 ? 2 : w < 1500 ? 3 : w <= 3000 ? 4 : 5]++;
  }
  Log.printf("REC: %u pulses kept. Last %u: <80us %u | 80-250 %u | 250-600 %u | 600-1500 %u | 1.5-3ms %u | >3ms %u\n",
             capLen, show, b[0], b[1], b[2], b[3], b[4], b[5]);

  FixedCode fc;
  FcResult res{};
  const char* err = nullptr;
  if (fc_analyze(capBuf, capLen, fc, &err, &res)) {
    Log.printf("  decodable: %d identical frames, skew %+dus. 'capture N' would accept it if it sees %d+.\n",
               res.frames, res.skew, CAPTURE_MIN_FRAMES);
    printUnits("     ", fc);
  } else {
    Log.printf("  not decodable as a fixed code (%s)\n", err ? err : "?");
  }
  Log.println("REC raw, oldest first (+high / -low, us):");
  for (uint16_t i = 0; i < show; i++) {
    Log.printf("%+d", tail[i].high ? (int)tail[i].us : -(int)tail[i].us);
    Log.print(i % 16 == 15 ? "\n" : " ");
    if (i % 64 == 63) yield();
  }
  Log.println("\nREC: end");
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
    if (captureChan) capturePulse(high, us);
    if (sniffUntil) sniffPulse(us);
    if (recUntil) capturePulse(high, us);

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
// FLASH short press: learn a Smilo key (1st = channel 1, 2nd = 2, 3rd = cancel).
// FLASH long press (>= 1.5 s): capture a Cuppon code, same cycle.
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
  if (longPress) {
    if (captureChan == 0) startCapture(1);
    else if (captureChan == 1) startCapture(2);
    else { stopModes(); Log.println("CAPTURE: cancelled"); }
  } else {
    if (learnRemote == 0) startLearn(1);
    else if (learnRemote == 1) startLearn(2);
    else { stopModes(); Log.println("LEARN: cancelled"); }
  }
}

// ----------------------------------------------------------- wifi + web
static void handleCommand(char* line);

static const char* modeName() {
  static char buf[20];
  if (learnRemote) snprintf(buf, sizeof(buf), "learning -> %u", learnRemote);
  else if (captureChan) snprintf(buf, sizeof(buf), "capturing -> %u", captureChan);
  else if (sniffUntil) snprintf(buf, sizeof(buf), "sniffing");
  else if (recUntil) snprintf(buf, sizeof(buf), "recording");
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
  handleCommand(buf);  // may block ~0.4 s while transmitting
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
  char json[440];
  snprintf(json, sizeof(json),
           "{\"ip\":\"%s\",\"rssi\":%d,\"up\":%lu,\"keys\":%u,\"c1\":%s,\"c2\":%s,"
           "\"mode\":\"%s\",\"heap\":%u,\"build\":\"%s\",\"out\":\"%s\",\"rb\":\"%s\","
           "\"mv\":\"%s\",\"next\":\"%s\",\"mqtt\":%s,\"md5\":\"%s\"}",
           WiFi.localIP().toString().c_str(), WiFi.RSSI(), (unsigned long)(millis() / 1000),
           store.count, store.codeValid[0] ? "true" : "false",
           store.codeValid[1] ? "true" : "false", modeName(), ESP.getFreeHeap(), BUILD,
           set.output == OUT_RELAY ? "relay" : "rf",
           set.relay == RB_HOLD ? "hold" : set.relay == RB_CYCLE ? "cycle" : "pulse",
           dirName(relays.active()), nextAction(), mqttUp() ? "true" : "false", sketchMd5());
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
  // GET /update). Same login as the page. Learned keys and recorded codes
  // live in the EEPROM sector, which an update doesn't touch.
  if (WEB_PASS[0]) otaServer.setup(&web, "/update", WEB_USER, WEB_PASS);
  else otaServer.setup(&web, "/update");
  Update.onStart([] {
    otaActive = true;
    stopModes();
    detachInterrupt(digitalPinToInterrupt(PIN_RF));  // quiet radio while flashing
    digitalWrite(PIN_TX, LOW);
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
//   <base>/status   online / offline (retained, last will)
//   <base>/state    JSON with settings + diagnostics (retained, every 60 s)
//   <base>/event    {"event_type":"remote_N","action":"..."} per Smilo press
//   <base>/cmd/...  door, up, down, stop, output_mode, relay_behavior, send_duration
// Which buttons exist depends on the output mode, so the discovery configs
// are re-sent (and unused ones deleted) whenever the mode changes.
#if HAVE_MQTT
static WiFiClient mqttNet;
static PubSubClient mqtt(mqttNet);
static char nodeId[24];  // unique per board: smilo_bridge_<chip id>
static uint32_t mqttNextTry = 0;
static uint32_t mqttBackoff = 2000;
static bool discoveryPending = true;
static bool statePending = true;
static uint32_t nextStateMs = 0;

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
  const bool rf = set.output == OUT_RF;
  const bool latch = !rf && latching();             // runs latch: needs Stop
  const bool cycle = !rf && set.relay == RB_CYCLE;  // one-button cycle: Door too
  discover("button", "door", (rf || cycle) ? "\"name\":\"Door\",\"cmd_t\":\"~/cmd/door\",\"ic\":\"mdi:garage-variant\"" : nullptr);
  discover("button", "up", !rf ? "\"name\":\"Up\",\"cmd_t\":\"~/cmd/up\",\"ic\":\"mdi:arrow-up-bold\"" : nullptr);
  discover("button", "down", !rf ? "\"name\":\"Down\",\"cmd_t\":\"~/cmd/down\",\"ic\":\"mdi:arrow-down-bold\"" : nullptr);
  discover("button", "stop", latch ? "\"name\":\"Stop\",\"cmd_t\":\"~/cmd/stop\",\"ic\":\"mdi:stop\"" : nullptr);
  discover("event", "remote",
           "\"name\":\"Remote\",\"stat_t\":\"~/event\",\"ic\":\"mdi:remote\","
           "\"event_types\":[\"remote_1\",\"remote_2\",\"remote_3\",\"remote_4\"]");
  discover("select", "output_mode",
           "\"name\":\"Output mode\",\"cmd_t\":\"~/cmd/output_mode\",\"stat_t\":\"~/state\","
           "\"val_tpl\":\"{{ value_json.output }}\",\"options\":[\"RF transmitter\",\"Relays\"],"
           "\"ent_cat\":\"config\",\"ic\":\"mdi:swap-horizontal\"");
  discover("select", "relay_behavior",
           "\"name\":\"Relay behavior\",\"cmd_t\":\"~/cmd/relay_behavior\",\"stat_t\":\"~/state\","
           "\"val_tpl\":\"{{ value_json.relay }}\",\"options\":[\"Pulse\",\"Hold\",\"Cycle\"],"
           "\"ent_cat\":\"config\",\"ic\":\"mdi:gesture-tap-hold\"");
  discover("number", "send_duration",
           "\"name\":\"Send duration\",\"cmd_t\":\"~/cmd/send_duration\",\"stat_t\":\"~/state\","
           "\"val_tpl\":\"{{ value_json.txtime }}\",\"min\":100,\"max\":5000,\"step\":100,"
           "\"unit_of_meas\":\"ms\",\"mode\":\"box\",\"ent_cat\":\"config\",\"ic\":\"mdi:timer-outline\"");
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
  Log.printf("MQTT: Home Assistant entities sent (%s)\n",
             rf ? "Door" : cycle ? "Door, Up, Down, Stop" : latch ? "Up, Down, Stop" : "Up, Down");
}

static void publishState() {
  char buf[320];
  snprintf(buf, sizeof(buf),
           "{\"output\":\"%s\",\"relay\":\"%s\",\"txtime\":%lu,\"moving\":\"%s\",\"next\":\"%s\","
           "\"rssi\":%d,\"uptime\":%lu,\"ip\":\"%s\",\"build\":\"%s\"}",
           outputName(), relayName(), (unsigned long)txBurstMs(), dirName(relays.active()),
           nextAction(), WiFi.RSSI(), (unsigned long)(millis() / 1000),
           WiFi.localIP().toString().c_str(), BUILD);
  mqtt.publish(topic("state").c_str(), buf, true);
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
    if (!strcmp(msg, "online")) discoveryPending = statePending = true;
    return;
  }
  static const char pre[] = BRIDGE_HOSTNAME "/cmd/";
  if (strncmp(t, pre, sizeof(pre) - 1) != 0) return;
  const char* c = t + sizeof(pre) - 1;
  if (otaActive) return;
  Log.printf("> %s %s   (Home Assistant)\n", c, msg);
  if (!strcmp(c, "door")) {
    doorPress(false, 0);
  } else if (!strcmp(c, "up")) {
    relayCommand(DIR_UP);
  } else if (!strcmp(c, "down")) {
    relayCommand(DIR_DOWN);
  } else if (!strcmp(c, "stop")) {
    stopRelays();
  } else if (!strcmp(c, "output_mode")) {
    if (!strcmp(msg, "Relays")) setOutput(OUT_RELAY);
    else if (!strcmp(msg, "RF transmitter")) setOutput(OUT_RF);
  } else if (!strcmp(c, "relay_behavior")) {
    if (!strcmp(msg, "Hold")) setRelayBehavior(RB_HOLD);
    else if (!strcmp(msg, "Cycle")) setRelayBehavior(RB_CYCLE);
    else if (!strcmp(msg, "Pulse")) setRelayBehavior(RB_PULSE);
  } else if (!strcmp(c, "send_duration")) {
    const long v = atol(msg);
    if (v >= 100 && v <= 5000) setTxTime(v);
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
    discoveryPending = statePending = true;
  }
  mqtt.loop();
  if (discoveryPending) {
    discoveryPending = false;
    publishDiscovery();
  }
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
      "  door         what a learned Smilo press does (RF: send code 1; relays: next of up/down)\n"
      "  up | down | stop   relay mode only\n"
      "  mode [rf|relay]    output mode (saved)\n"
      "  relaymode [pulse|hold|cycle]  relay behavior (saved); cycle = open, stop, close, stop\n"
      "  pulse [ms]   relay pulse length (default 600)\n"
      "  holdgap [ms] hold: release this long after the last Smilo frame (default 500)\n"
      "  maxrun [s]   hold/cycle: max run time; in cycle mode set it to the door's travel time (default 30)\n"
      "Smilo remotes:\n"
      "  learn 1..4   the next Smilo button pressed becomes remote N\n"
      "  list         show remotes, codes and settings\n"
      "  forget N     remove learned key #N\n"
      "  clear        remove all learned keys\n"
      "Fixed codes (Cuppon) for the transmitter (slot 1 = door, slot 2 = tests):\n"
      "  capture 1|2  record a remote button\n"
      "  send 1|2 [n] transmit a recorded code (n frames; default: a txtime burst)\n"
      "  txtime [ms]  how long each send lasts (default 1000)\n"
      "  show 1|2     print a recorded code's pulse pattern\n"
      "  selftest 1|2 [n]  transmit with the receiver listening and check it hears the same code\n"
      "  drop 1|2     delete a recorded code\n"
      "Diagnostics:\n"
      "  sniff [s]    receiver health check (default 15 s)\n"
      "  rec [s]      hold a remote button: dump raw pulses after s seconds (default 4)\n"
      "  raw          dump raw pulse timings of the next Smilo frame\n"
      "  stats        decoder counters\n"
      "  wifi | mqtt  network status\n"
      "  version      firmware build time"));
}

static void printSettings() {
  Log.printf("output: %s | relay behavior: %s | pulse %u ms | holdgap %u ms | maxrun %u s | txtime %lu ms\n",
             outputName(), relayName(), set.pulseMs, set.holdGapMs, set.maxRunS,
             (unsigned long)txBurstMs());
  if (set.output == OUT_RELAY) Log.printf("next door press: %s\n", nextAction());
}

static void printMqtt();  // MQTT section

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

static void handleCommand(char* line) {
  char* cmd = strtok(line, " \t");
  char* arg = strtok(nullptr, " \t");
  char* arg2 = strtok(nullptr, " \t");
  if (!cmd) return;
#if HAVE_WIFI
  if (otaActive) {
    Log.println("OTA update in progress, try again after the reboot");
    return;
  }
#endif
  const int n = arg ? atoi(arg) : -1;
  const bool ch = n == 1 || n == 2;
  // Optional repeat count for send/selftest.
  const int reps = arg2 ? atoi(arg2) : 0;
  const uint8_t frames = (reps >= 1 && reps <= 255) ? (uint8_t)reps : 0;  // 0 = default
  long v;

  if (!strcmp(cmd, "help")) {
    printHelp();
  } else if (!strcmp(cmd, "door")) {
    doorPress(false, 0);
  } else if (!strcmp(cmd, "up")) {
    relayCommand(DIR_UP);
  } else if (!strcmp(cmd, "down")) {
    relayCommand(DIR_DOWN);
  } else if (!strcmp(cmd, "stop")) {
    stopRelays();
  } else if (!strcmp(cmd, "mode")) {
    if (arg && !strcmp(arg, "rf")) setOutput(OUT_RF);
    else if (arg && !strcmp(arg, "relay")) setOutput(OUT_RELAY);
    else Log.printf("output: %s  ('mode rf' or 'mode relay')\n", outputName());
  } else if (!strcmp(cmd, "relaymode")) {
    if (arg && !strcmp(arg, "pulse")) setRelayBehavior(RB_PULSE);
    else if (arg && !strcmp(arg, "hold")) setRelayBehavior(RB_HOLD);
    else if (arg && !strcmp(arg, "cycle")) setRelayBehavior(RB_CYCLE);
    else Log.printf("relay behavior: %s  ('relaymode pulse|hold|cycle')\n", relayName());
  } else if (!strcmp(cmd, "pulse")) {
    if (numArg(arg, 100, 5000, v, "pulse")) { set.pulseMs = v; applySettings(); saveStore(); }
    Log.printf("pulse: %u ms\n", set.pulseMs);
  } else if (!strcmp(cmd, "holdgap")) {
    if (numArg(arg, 200, 3000, v, "holdgap")) { set.holdGapMs = v; applySettings(); saveStore(); }
    Log.printf("holdgap: %u ms\n", set.holdGapMs);
  } else if (!strcmp(cmd, "maxrun")) {
    if (numArg(arg, 1, 600, v, "maxrun")) { set.maxRunS = v; applySettings(); saveStore(); }
    Log.printf("maxrun: %u s\n", set.maxRunS);
  } else if (!strcmp(cmd, "list")) {
    Log.printf("%u learned Smilo key(s):\n", store.count);
    for (uint8_t i = 0; i < store.count; i++)
      Log.printf("  #%u serial=%07lX button=%X  remote %u\n", i,
                    (unsigned long)(store.keys[i].fix & 0x0FFFFFFF),
                    (unsigned)(store.keys[i].fix >> 28), store.keys[i].remote);
    Log.println("Recorded codes (1 = door, 2 = tests):");
    printCode(1);
    printCode(2);
    printSettings();
  } else if (!strcmp(cmd, "learn") && n >= 1 && n <= MAX_REMOTE_NO) {
    startLearn(n);
  } else if (!strcmp(cmd, "forget") && n >= 0 && n < store.count) {
    for (uint8_t i = n; i + 1 < store.count; i++) store.keys[i] = store.keys[i + 1];
    store.count--;
    saveStore();
    Log.printf("forgot key #%d\n", n);
  } else if (!strcmp(cmd, "clear")) {
    store.count = 0;
    saveStore();
    Log.println("all Smilo keys removed");
  } else if (!strcmp(cmd, "capture") && ch) {
    startCapture(n);
  } else if (!strcmp(cmd, "send") && ch) {
    if (store.codeValid[n - 1]) transmitCode(n, frames);
    else Log.printf("no code recorded in slot %d\n", n);
  } else if (!strcmp(cmd, "selftest") && ch) {
    if (store.codeValid[n - 1]) {
      stopModes();
      loopbackTest(n, frames ? (frames > 20 ? 20 : frames) : SELFTEST_FRAMES);
    } else {
      Log.printf("no code recorded in slot %d; 'capture %d' first\n", n, n);
    }
  } else if (!strcmp(cmd, "txtime")) {
    if (numArg(arg, 100, 25500, v, "txtime")) setTxTime(v);
    Log.printf("txtime: each send lasts %lu ms", (unsigned long)txBurstMs());
    for (uint8_t c = 1; c <= 2; c++)
      if (store.codeValid[c - 1])
        Log.printf("  (code %u: %u frames)", c, framesFor(store.codes[c - 1], txBurstMs()));
    Log.println();
  } else if (!strcmp(cmd, "show") && ch) {
    printCode(n);
  } else if (!strcmp(cmd, "drop") && ch) {
    store.codeValid[n - 1] = 0;
    saveStore();
    Log.printf("code %d deleted\n", n);
  } else if (!strcmp(cmd, "raw")) {
    rawArmed = true;
    Log.println("RAW: press a Smilo key...");
  } else if (!strcmp(cmd, "rec")) {
    startRec(n > 0 && n <= 20 ? n : 4);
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
  } else if (captureChan) {
    // N long blinks per 2.4 s.
    const uint32_t t = now % 2400;
    on = t < captureChan * 800u && (t % 800) < 500;
  }
  digitalWrite(PIN_LED, on ? LOW : HIGH);
}

// ----------------------------------------------------------------- main
void setup() {
  for (uint8_t i = 0; i < 2; i++) {
    relayWrite(i, false);  // set the level before enabling the output
    pinMode(PIN_RELAY[i], OUTPUT);
  }
  digitalWrite(PIN_TX, LOW);  // carrier off
  pinMode(PIN_TX, OUTPUT);
  pinMode(PIN_LED, OUTPUT);
  digitalWrite(PIN_LED, HIGH);
  pinMode(PIN_BUTTON, INPUT_PULLUP);
  pinMode(PIN_RF, INPUT);

  Serial.begin(115200);
  delay(100);
  loadStore();
  relays.onChange = onRelayChange;
  applySettings();
  Log.println(F("\n\nSmilo bridge ready. Press a Smilo key; type 'help'."));
  Log.printf("build %s\n", BUILD);
  Log.printf("output: %s%s%s\n", outputName(), set.output == OUT_RELAY ? ", relay behavior: " : "",
             set.output == OUT_RELAY ? relayName() : "");
  Log.printf("%u learned Smilo key(s), codes: %s %s\n", store.count,
                store.codeValid[0] ? "[1]" : "[ ]", store.codeValid[1] ? "[2]" : "[ ]");
  startWifi();
  mqttSetup();

  attachInterrupt(digitalPinToInterrupt(PIN_RF), onRfEdge, CHANGE);
}

void loop() {
  drainRf();
  updateCapture();
  updateSniff();
  updateRec();
  handleButton();
  handleSerial();
  updateRelays();
  updateLed();
  updateWifi();
  mqttLoop();
}
