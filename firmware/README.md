# Smilo bridge firmware

A NodeMCU (ESP8266) with a WL101-341 433 MHz receiver listens for **Nice Smilo** remotes. Up to four remotes can be learned, one button each, and all of them operate the same door. The output mode is chosen at run time:

- **RF transmitter (no wiring to the door).** A WL102-341 transmitter sends a recorded copy of the **Cuppon** remote's signal, so the Cuppon SN-32 NV thinks its own remote was pressed.
- **Relays.** Two relays, UP and DOWN, with three behaviors:
  - **pulse:** each press alternates up/down with a short press.
  - **hold:** each press alternates up/down, and the relay stays on while the Smilo button is held.
  - **cycle:** open, stop, close, stop, like a garage door opener.

It can also appear in **Home Assistant** through MQTT discovery.

```
Smilo remotes ))) KeeLoq ))) WL101 ─► NodeMCU ─► WL102 ))) Cuppon fixed code ))) SN-32 NV   (RF mode)
                                          └─► UP / DOWN relays                              (relay mode)
                                          └─► Wi-Fi: web page, OTA, Home Assistant (MQTT)
```

## Why this works

**Smilo (receive side).** Nice Smilo is **KeeLoq** at 433.92 MHz, AM/OOK, 64 bits, with "8-bit serial in hop, simple learning" ([Flipper Unleashed supported systems](https://github.com/DarkFlippers/unleashed-firmware/blob/dev/documentation/SubGHzSupportedSystems.md)). Each frame has two halves:

| bits | content | changes per press? |
|---|---|---|
| 0–31 | encrypted "hop" (counter, button, serial check) | yes |
| 32–59 | serial number, clear text | no |
| 60–63 | button, clear text | no |

The bridge learns the clear-text half once and matches it on every press. It never decrypts anything or needs Nice's manufacturer key. It also refuses a rolling code it has already accepted (the last 32, kept in RAM). The decoder timing comes from Flipper's [`keeloq.c`](https://github.com/flipperdevices/flipperzero-firmware/blob/dev/lib/subghz/protocols/keeloq.c): TE = 400 µs, a 1 bit is TE high + 2 TE low, a 0 bit is 2 TE high + TE low, and there's a 10 TE header gap. TE and the receiver's duty-cycle skew are measured from each preamble.

**Cuppon (transmit side).** The SN-32 NV is a **fixed-code** receiver ("Fix Code", 42 remotes). A fixed-code remote sends the same frame on every press, so it can be recorded once and replayed forever. [`fixedcode.h`](smilo_bridge/fixedcode.h) handles this:

1. It records the held remote.
2. It finds the frame that repeats identically.
3. It works out the base time unit and the receiver's skew, then stores every pulse as a whole number of units. Replaying those numbers gives a clean signal without the receiver's distortion.

It doesn't need to know the protocol. The tests cover EV1527, PT2262, and 1:2-ratio CAME-style codes.

## Wiring

```
WL101-341 (receiver)     NodeMCU
  VCC  ───────────────── 3V3     (3.3 V keeps DATA safe for the ESP8266)
  GND  ───────────────── GND
  DATA ───────────────── D2      (either DATA pin)
  ANT  ── 17.3 cm straight wire

WL102-341 (transmitter)  NodeMCU
  VCC  ───────────────── 3V3     (the module is rated 2.0–3.6 V)
  GND  ───────────────── GND
  DATA ───────────────── D5
  ANT  ── 17.3 cm straight wire

Relay module (relay mode) NodeMCU
  IN1 (UP)  ──────────── D1
  IN2 (DOWN) ─────────── D6
  VCC  ───────────────── VIN (5 V from USB)
  GND  ───────────────── GND
```

**Wiring tips**
- Keep the two antennas apart (about 10 cm or more) and pointing the same way.
- The bridge pauses its receiver while transmitting, so it won't decode its own signal.
- D1, D5 and D6 stay quiet during boot. Don't use D3, D4 or D8 for outputs.
- You only need the module(s) for the output mode you use. In RF mode the relays are never energised.

**Relay board warning:** many blue 5 V relay boards are active-LOW. At 3.3 V, the ESP8266's "HIGH" doesn't always switch them fully off. If a relay stays on, use one of these:
- a board with an H/L trigger jumper set to **H**, with `RELAY_ACTIVE_LOW = false`
- a 3.3 V relay board

If you use relays on the Cuppon instead of the transmitter, the safest option is to wire them across the UP/DOWN pads of a spare Cuppon remote. Don't touch the SN-32's terminals unless you've measured that they aren't at 220 V.

## Flashing (macOS)

macOS already includes drivers for the NodeMCU's USB-serial chip (CH340 or CP2102), so you don't need to install any. Plug the board in with a **data** USB cable, then run:

```sh
brew install arduino-cli      # once
./firmware/flash.sh           # compile + upload + serial monitor
```

The first run installs the ESP8266 board package. The script finds the board's port on its own. Other modes:

| command | what it does |
|---|---|
| `./firmware/flash.sh build` | compile only |
| `./firmware/flash.sh upload` | compile + upload |
| `./firmware/flash.sh monitor` | serial monitor (Ctrl-C to quit) |
| `./firmware/flash.sh ota` | compile + upload over Wi-Fi (see Wireless updates) |
| `./firmware/flash.sh ports` | list candidate serial ports |
| `./firmware/flash.sh test` | run the host-side tests |

If the upload fails, try these in order:
1. **Slower speed:** `UPLOAD_BAUD=115200 ./firmware/flash.sh upload`
2. **Manual boot mode:** hold the board's FLASH button while the upload starts.
3. **Several ports:** if more than one shows up, pick yours with `PORT=/dev/cu.usbserial-XXXX`.

**Arduino IDE instead:**
1. Add `https://arduino.esp8266.com/stable/package_esp8266com_index.json` in Settings → Additional boards manager URLs.
2. Install **esp8266** in Boards Manager.
3. Select **NodeMCU 1.0 (ESP-12E Module)** and open `smilo_bridge/smilo_bridge.ino`.

## Wi-Fi web page

Without a `secrets.h` file, Wi-Fi stays off. To turn it on:

```sh
cp firmware/smilo_bridge/secrets.example.h firmware/smilo_bridge/secrets.h
# edit secrets.h: WIFI_SSID, WIFI_PASS, and a WEB_PASS for the page login
./firmware/flash.sh
```

- **Your passwords stay local.** `secrets.h` is git-ignored, so they never get committed.
- **2.4 GHz only.** The ESP8266 can't see 5 GHz networks.
- **Finding the page.** At boot, the serial monitor prints `WIFI: connected … Open http://192.168.x.x/`. Open that address, or `http://smilo-bridge.local/`, on a phone or laptop on the same network. Log in with `WEB_USER` / `WEB_PASS`.

The page has:
- **Door buttons that follow the output mode:**
  - RF mode: one **Door** button (sends the recorded code).
  - Relay mode: **Up** and **Down**, plus **Stop** in hold mode. The moving direction lights up.
- **Settings:** output mode (RF / Relays) and relay behavior (Pulse / Hold).
- **Setup buttons** for learn, record, send, self-test, sniff and list.
- **A live log** showing the same output as the serial monitor.
- **A command box** that runs any serial command.

Type `wifi` in the serial monitor to see the connection status and the page address.

**Things to know:**
- The login uses plain HTTP basic auth. That's fine on your home network, but don't forward the port to the internet.
- Wi-Fi transmissions cause supply spikes that can add noise at the receiver. If `sniff` shows much more idle noise with Wi-Fi on, or Smilo decoding gets worse, add the 100 nF capacitor across the receiver's VCC/GND.

## Output modes

Switch at any time with the `mode` command, the web page, or Home Assistant. The setting is saved.

**RF transmitter** (`mode rf`): every learned Smilo press sends the recorded Cuppon code from slot 1 for `txtime` (default 1 s). Slot 2 is free for tests (`capture 2`, `send 2`).

**Relays** (`mode relay`): Smilo presses alternate between UP and DOWN. Both remotes share the same alternation. Pick the relay behavior with `relaymode`:

| behavior | Smilo press | Up / Down from the page or HA |
|---|---|---|
| `pulse` (default) | the relay closes for `pulse` ms (default 600), like a wall button | same pulse |
| `hold` | the relay stays on while the Smilo button is held | runs until **Stop**, the opposite button, or `maxrun` |
| `cycle` | open → stop → close → stop → … (see below) | runs until **Stop**, the opposite button, or `maxrun` |

**Cycle** works like a one-button garage door opener:
- **Open:** the UP relay switches on and stays on.
- **Stop:** the next press turns everything off.
- **Close and stop:** the press after that runs DOWN, and the one after stops it.

If nobody presses stop, the move ends by itself after `maxrun` seconds and the door is assumed to be at its end. The next press then starts the opposite move instead of a stop. Set `maxrun` to the door's full travel time plus a second or two, e.g. `maxrun 25`.

Cycle mode assumes the relays drive the motor, or a controller input that needs a held signal: a move lasts as long as its relay is on. If your controller instead needs separate open, close and stop pulses, cycle mode needs a third relay for stop, so ask before relying on it.

Hold mode is built for imperfect reception:
- **Brief dropouts are ignored.** A few lost frames don't stop the motor: the relay releases `holdgap` ms (default 500) after the last frame received.
- **A long dropout resumes in the same direction.** It counts as the same press, recognised by its unchanged rolling code, so it can't flip the direction.
- **There's a hard time limit.** A press never runs longer than `maxrun` seconds (default 30). After that it stays stopped until you release and press again. The same applies after Stop. (In cycle mode, `maxrun` is the travel time.)

These protections apply in every mode:
- Up and down are never on together.
- Reversing always waits 300 ms with both relays off, so even a motor wired straight to the relays never gets a hard reversal.

The logic lives in [`relay_ctl.h`](smilo_bridge/relay_ctl.h) and is covered by host tests, including a 10-minute random-command run.

## Home Assistant

The bridge uses MQTT discovery, so its entities appear in Home Assistant automatically, with no YAML.

1. **Set up a broker.** In Home Assistant, install the **Mosquitto broker** add-on, then add the **MQTT** integration. Create an HA user for the bridge (Settings → People → Users), and use those credentials below.
2. **Add the broker to `secrets.h`.** Use the broker's IP address, because the ESP8266 can't resolve `.local` names:
   ```c
   #define MQTT_HOST "192.168.1.10"
   #define MQTT_USER "smilo"
   #define MQTT_PASS "..."
   ```
3. **Flash the bridge:** `./firmware/flash.sh ota`, or over USB. The log shows `MQTT: connected` and then `Home Assistant entities sent`.

**What appears**, on a device called **Smilo bridge**:

| Entity | Type | Notes |
|---|---|---|
| Door | button | RF mode: sends the door code. Relay cycle mode: the next cycle step (open / stop / close / stop). |
| Up, Down | buttons | Relay mode only. |
| Stop | button | Relay mode with hold or cycle behavior. |
| Remote | event | Fires `remote_1` … `remote_4` on each learned Smilo press. The `action` attribute is `transmit`, `up`, `down` or `stop`. Use it in automations, e.g. "when remote 1 is used, turn on the garage light". |
| Output mode | select (config) | RF transmitter / Relays |
| Relay behavior | select (config) | Pulse / Hold / Cycle |
| Send duration | number (config) | `txtime`, 100–5000 ms |
| Wi-Fi signal, Uptime, IP address, Firmware | diagnostic sensors | |

Changing the output mode swaps the buttons: the bridge re-sends its discovery configs and removes the ones that no longer apply. The device shows unavailable when the bridge goes offline (MQTT last will). Learn, record and forget stay off Home Assistant on purpose, so an automation can't re-pair a remote.

Topics, for debugging with `mosquitto_sub -v -t 'smilo-bridge/#'`:
- `smilo-bridge/status`: `online` / `offline`
- `smilo-bridge/state`: JSON with the settings and diagnostics
- `smilo-bridge/event`: one message per Smilo press
- `smilo-bridge/cmd/…`: commands from Home Assistant

The `mqtt` command shows the connection status.

## Wireless updates (OTA)

When Wi-Fi is on, the bridge accepts new firmware over the network. This only works once the first OTA-capable build is on the board, so flash that one over USB.

```sh
./firmware/flash.sh ota
```

This command:
1. Reads the host name and web login from `secrets.h`.
2. Asks the bridge which firmware it's running (build time and checksum).
3. Compiles the firmware. If it's byte-for-byte what the bridge already runs, it stops there; `FORCE=1` uploads anyway.
4. Uploads to `http://smilo-bridge.local/update`.
5. Waits for the reboot and checks that the running firmware's MD5 matches the uploaded file.

All requests go over IPv4. On macOS, a `.local` lookup that also asks for IPv6 stalls for 5 s, because the ESP8266 never answers it.

If `.local` names don't resolve on your network, use the IP address instead: `HOST=192.168.1.130 ./firmware/flash.sh ota`.

**Other ways to update:**
- **Browser:** the web page footer has an **update (OTA)** link (the built-in upload form at `/update`), where you can pick a `.bin` from any browser.
- **Build without uploading:** `arduino-cli compile --fqbn esp8266:esp8266:nodemcuv2 --output-dir /tmp/out firmware/smilo_bridge` writes `/tmp/out/smilo_bridge.ino.bin`.

**Things to know:**
- **Your settings survive.** Learned remotes, recorded codes, the output mode and relay settings live in a separate flash sector that updates don't touch.
- **The bridge goes quiet while flashing.** It stops listening and transmitting, logs `OTA: 10% … 100%`, then reboots.
- **A failed upload changes nothing.** The bridge keeps running the old firmware.
- **The update page uses the web login.** Its plain HTTP basic auth is fine on a home network, but don't forward it to the internet.
- **Checking the version:** the `version` command, the boot log and the page footer all show the build time.

## Setup

Open the serial monitor at **115200 baud** with line ending **Newline**.

### 1. Record the Cuppon door code (RF mode)

The shutter will move while you do this, because the SN-32 also hears its own remote.

1. Type `capture 1`.
2. Hold the Cuppon remote close to the bridge and **press and hold** its button. Within a second or two you should see something like this:
   ```
   CAPTURE: recorded slot 1 from 7 identical frames (receiver skew +70us)
     code 1: base=320us pulses=50 frame=41ms  EV1527/PT2262-style 24 bits = C5A39E
   ```
3. Test: `send 1` should move the shutter exactly as the Cuppon remote does.

Skip this step in relay mode.

### 2. Learn the Smilo remotes

1. Press the Smilo button you want to use. You should see:
   ```
   smilo  serial=xxxxxxx button=N  hop=XXXXXXXX  te=400us skew=+60us bits=66
     unknown remote ('learn 1' / 'learn 2', or press FLASH)
   ```
   Press it again. `serial` and `button` stay the same and `hop` changes. That confirms the decoding is right.
2. Type `learn 1` and press the first remote's button. Then type `learn 2` and press the second remote's button.

Now each press does the door action for the current output mode (see Output modes). Home Assistant gets a `remote_1` or `remote_2` event.

### Without a computer

Use the board's FLASH button:

| FLASH press | 1st | 2nd | 3rd |
|---|---|---|---|
| short (< 1.5 s): learn a Smilo remote | remote 1 (LED: 1 short blink) | remote 2 (2 short blinks) | cancel |
| long (≥ 1.5 s): capture a Cuppon button | slot 1, door (LED: 1 long blink) | slot 2, test (2 long blinks) | cancel |

### Commands

| command | what it does |
|---|---|
| `door` | what a learned Smilo press does (RF: send code 1; relays: the next of up/down) |
| `up` / `down` / `stop` | relay mode: move or stop |
| `mode [rf\|relay]` | show or set the output mode |
| `relaymode [pulse\|hold\|cycle]` | show or set the relay behavior |
| `pulse [ms]` | relay pulse length (default 600) |
| `holdgap [ms]` | hold mode: release this long after the last Smilo frame (default 500) |
| `maxrun [s]` | hold / cycle: maximum run time; in cycle mode the door's travel time (default 30) |
| `capture 1` / `capture 2` | record a fixed-code remote button: slot 1 = door code, slot 2 = tests |
| `send 1` / `send 2` `[n]` | transmit the recorded code: a 1 s burst by default, or exactly n frames |
| `txtime [ms]` | show or set how long each send lasts (default 1000 ms, saved across reboots) |
| `show 1` / `show 2` | print a recorded code's protocol guess and pulse pattern |
| `selftest 1` / `selftest 2` `[n]` | transmit with the receiver listening; PASS means the WL102 sends the code correctly |
| `drop 1` / `drop 2` | delete a recorded code |
| `learn 1` … `learn 4` | the next Smilo button pressed becomes remote N |
| `list` | show remotes, recorded codes and settings |
| `forget N` / `clear` | remove one Smilo key / all Smilo keys |
| `sniff [s]` | receiver health check: edges/s, pulse widths, first remote burst |
| `rec [s]` | hold a remote button; after s seconds (default 4) dump its raw pulses and try to decode them |
| `raw` | dump raw pulse timings of the next Smilo frame |
| `stats` | broken-frame count, ISR overflows, free memory |
| `wifi` / `mqtt` | Wi-Fi / Home Assistant connection status |
| `version` | firmware build time (to confirm an update took) |

## Troubleshooting

- **`send` does nothing, and you're not sure the transmitter works.**
  1. Run `selftest 1`. PASS means the WL102 is wired right and sends the recorded code correctly.
  2. Then try another fixed-code device, such as a 433 MHz remote socket set (FHT-7901 / Proove / REV): `capture 2` with its remote, then `send 2`. If the socket clicks, record and replay work end to end.
  3. If both pass but the target still ignores `send`, the cause is range: fit the 17.3 cm antenna, move closer, or try `txtime 2000`.
- **`capture` times out.** Type `rec` and hold the remote button until the dump appears. To analyze the dump on the Mac with the firmware's own decoder:
  ```sh
  clang++ -std=c++17 -O1 firmware/test/rec_analyze.cpp -o /tmp/rec_analyze
  /tmp/rec_analyze < saved-serial-log.txt
  ```

- **Capture times out.**
  - Hold the remote within about 30 cm of the bridge and keep the button down for 2–3 s.
  - The timeout message gives the reason. For example, "not enough identical repeats" means the signal is weak or noisy.
  - If the message says "that's the Smilo", you pressed the wrong remote.
- **`send` doesn't move the shutter, but the capture looked fine.**
  - Move the bridge closer to the SN-32. The WL102 at 3.3 V has modest range.
  - Send a longer burst, e.g. `txtime 2000`. Some receivers want more repeats.
- **Nothing prints when you press a Smilo key.**
  - Check the receiver wiring and antenna.
  - Run `raw` and press the key. If no dump appears, no KeeLoq header is getting through.
- **`RAW: frame broke after N bits`.** The signal is reaching the receiver but is noisy. Move closer or improve the antenna. If it keeps happening, paste the dump.

## Security note

Fixed codes like the Cuppon's can be recorded and replayed by anyone, which is exactly what this bridge does. The door is no less secure than it already is with Cuppon remotes. On the Smilo side, someone could still capture a press while jamming your receiver and replay it once later. The bridge only rejects codes it has already seen.

## Host tests

The decoders and the relay controller have no Arduino dependencies. Run every suite with:

```sh
./firmware/flash.sh test
```
