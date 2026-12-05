# Smilo bridge firmware

A NodeMCU (ESP8266) with a WL101-341 433 MHz receiver listens for **Nice Smilo** remotes and drives a door's tubular motor directly through two solid state relays, UP and DOWN. Up to four remotes can be learned, one button each.

The bridge is the only thing that runs the motor, so it knows where the door is: it times every run and works out the position in percent. The web page shows it, **Home Assistant** gets the door as a cover with a position, and you can send the door to any position, e.g. 30 % open.

```
Smilo remotes ))) KeeLoq ))) WL101 ─► NodeMCU ─► SSR UP / SSR DOWN ─► tubular motor (220 V)
                                          └─► Wi-Fi: web page, OTA, Home Assistant (MQTT)
```

## Why this works

**Smilo remotes.** Nice Smilo is **KeeLoq** at 433.92 MHz, AM/OOK, 64 bits, with "8-bit serial in hop, simple learning" ([Flipper Unleashed supported systems](https://github.com/DarkFlippers/unleashed-firmware/blob/dev/documentation/SubGHzSupportedSystems.md)). Each frame has two halves:

| bits | content | changes per press? |
|---|---|---|
| 0–31 | encrypted "hop" (counter, button, serial check) | yes |
| 32–59 | serial number, clear text | no |
| 60–63 | button, clear text | no |

The bridge learns the clear-text half once and matches it on every press. It never decrypts anything or needs Nice's manufacturer key. It also refuses a rolling code it has already accepted (the last 32, kept in RAM). The decoder timing comes from Flipper's [`keeloq.c`](https://github.com/flipperdevices/flipperzero-firmware/blob/dev/lib/subghz/protocols/keeloq.c): TE = 400 µs, a 1 bit is TE high + 2 TE low, a 0 bit is 2 TE high + TE low, and there's a 10 TE header gap. TE and the receiver's duty-cycle skew are measured from each preamble.

**Door position.** The motor only turns while a relay is on, and its own limit switches stop it at the ends. So the position is the run time divided by the full travel time, with separate times for opening and closing ([`door_ctl.h`](smilo_bridge/door_ctl.h)):

- **Every move to an end keeps the relay on well past the set travel time.** The extra is 50 % of the travel time plus 10 s, so the motor reaches its limit switch even if the estimate has drifted or the motor has become slower (cold, worn, iced up). Running on against the limit does no harm, because the limit switch has already cut the motor. After that the position is exact again.
- **The door counts as open or closed before the relay goes off.** 10 % of the travel time plus 1 s past the end, the bridge reports it open or closed. A remote press, or a command from the web page or Home Assistant, then moves it the other way at once; it doesn't have to stop the run-on first.
- **No run lasts longer than that.** There is no separate run-time limit to set. With a 30 s door the relay is on for at most 55 s.
- **The position survives reboots and power cuts.** It is saved to flash on every motor start and stop ([`pos_log.h`](smilo_bridge/pos_log.h)).
- **If the power fails while the door moves, the position becomes unknown.** The next full open or close fixes it: a run that lasts a full travel time must have reached the end. You can also tell the bridge where the door is (`setpos`, or the buttons on the web page).

## Wiring

The full diagram is in [`wiring.html`](wiring.html).

```
WL101-341 (receiver)     NodeMCU
  VCC  ───────────────── 3V3     (3.3 V keeps DATA safe for the ESP8266)
  GND  ───────────────── GND
  DATA ───────────────── D2      (either DATA pin)
  ANT  ── 17.3 cm straight wire

Solid state relays       NodeMCU
  SSR UP    3 (+) ────── D1
  SSR DOWN  3 (+) ────── D6
  both      4 (−) ────── GND

220 V side
  L (live, from the breaker) ── terminal 1 of both SSRs
  SSR UP    2 ─────────────── motor brown   (opens)
  SSR DOWN  2 ─────────────── motor black   (closes)
  N (neutral) ─────────────── motor blue    (common)
  PE (earth) ──────────────── motor yellow-green
```

- **Switch the breaker off before working on the 220 V side.** Put everything in a closed box, with the 220 V wiring kept apart from the NodeMCU side.
- **The relays must be the only thing driving the motor.** Disconnect the old controller from it completely.
- **The capacitor stays where it was.** If the old controller had a capacitor between the motor's two direction wires, keep it between brown and black. Most tubular motors have it built in.
- **Power the NodeMCU from a 5 V USB adapter.**
- **D1 and D6 stay low during boot,** so the motor never twitches when the board starts. Don't use D3, D4 or D8 for the relays.

**About the Fotek SSR-40 DA:**
- **Its input takes 3–32 V DC,** so the NodeMCU's 3.3 V pins drive it directly. If an SSR's LED lights but the motor doesn't run, drive it from `VIN` through an NPN transistor. The logic stays the same (HIGH = on).
- **Its output switches AC only (24–380 V AC).** It can't switch DC or low-voltage contacts.
- **The SSR that is off sees more than mains voltage.** The motor's capacitor causes this, and it is close to a 380 V AC SSR's limit. If an SSR dies, or the motor hums in both directions, use an SSR rated 480 V AC or more, or a mechanical relay.

**Using a mechanical relay board instead:** wire IN1 to D1, IN2 to D6, VCC to VIN and GND to GND. Set `RELAY_ACTIVE_LOW = true` in `smilo_bridge.ino`, since most blue relay boards switch on when IN is LOW.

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
3. Select **NodeMCU 1.0 (ESP-12E Module)** with a Flash Size that has a filesystem (the default, FS:2MB, is fine). The position is saved there.
4. Open `smilo_bridge/smilo_bridge.ino`.

**Updating from the RF-transmitter firmware:** learned remotes are kept. Each slot gets the first key that was learned as that remote. Hold mode stays hold, and pulse and cycle become cycle. The travel times start at 60 s, so measure them (setup step 3).

## Setup

Open the serial monitor at **115200 baud** with line ending **Newline**, or use the web page (next section). The web page's command box takes the same commands.

### 1. Learn the remotes

1. Press the Smilo button you want to use. You should see:
   ```
   smilo  serial=xxxxxxx button=N  hop=XXXXXXXX  te=400us skew=+60us bits=66
     unknown remote ('learn 1' .. 'learn 4', or press FLASH)
   ```
   Press it again. `serial` and `button` stay the same and `hop` changes. That confirms the decoding is right.
2. Type `learn 1` and press the first remote's button within 15 s. Use `learn 2` … `learn 4` for the others. Learning a slot again replaces it, and `forget N` empties it.

**Without a computer:** press the board's FLASH button. Each short press picks the next slot: 1st press remote 1, 2nd remote 2, up to the 4th, and the 5th cancels. The LED blinks the slot number. A long press (1.5 s) also cancels.

### 2. Check the direction

1. Type `close` and watch the door. If it opens instead, switch the breaker off and swap the motor's brown and black wires at the SSRs.
2. Wait until the motor stops at its limit. A few seconds later the bridge reports `door: closed, 0%`. The relay stays on a while longer to be sure, then the log says `relay OFF (closed)`.

### 3. Measure the travel times

Until you do, both are 60 s. That's deliberately long: a run to an end must never stop before the motor's limit switch, and running on against the limit does no harm. With 60 s the relay stays on for up to 100 s. If your door takes longer than that, set both higher first, e.g. `opentime 120` and `closetime 120`.

1. With the door closed, type `open` and time it with a stopwatch until the motor stops at the top. Then type `opentime 24.5` (your time, in seconds).
2. Type `close`, time it the same way, then type `closetime 22`. Closing is usually a little faster than opening.

The open and close times can also be set on the web page or in Home Assistant. Better times give better positions. Small errors don't matter much, because every full open or close corrects the position.

**Round up, not down.** The bridge reports the door open or closed 10 % past the set time. If the time is set shorter than that, the door is still moving when the bridge says it has arrived. The relay keeps it going to the limit anyway, but positions in between are off.

### 4. Pick the remote behavior

| `behavior` | a remote press |
|---|---|
| `cycle` (default) | open → stop → close → stop → …, like a garage door opener. A move runs to the end by itself. |
| `hold` | the door moves while the button is held, and stops when you let go |

Either way the direction is the one that can move: a fully open door closes, a fully closed door opens, and a door stopped halfway goes the opposite way from its last move.

**Hold mode copes with weak reception:**
- **Brief dropouts are ignored.** A few lost frames don't stop the motor: it stops `holdgap` ms (default 500) after the last frame received.
- **A long dropout continues in the same direction.** The bridge recognizes the same press by its unchanged rolling code, so it can't reverse the door.

**These protections apply in every mode:**
- Up and down are never on together.
- Reversing always waits 300 ms with both relays off.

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
- **The door:**
  - its state and position, with a progress bar
  - **Open**, **Stop** and **Close** buttons
  - a **Go to** slider for any position
  - while the position is unknown: **It's closed now** / **It's open now** buttons
- **Remotes:** the four slots, each with **Learn** and **Forget**.
- **Settings:** remote behavior (Hold / Cycle), open time and close time.
- **Diagnostics:** sniff, raw dump, list.
- **A live log** showing the same output as the serial monitor, and **a command box** that runs any serial command.

Type `wifi` in the serial monitor to see the connection status and the page address.

**Things to know:**
- The login uses plain HTTP basic auth. That's fine on your home network, but don't forward the port to the internet.
- Wi-Fi transmissions cause supply spikes that can add noise at the receiver. If `sniff` shows much more idle noise with Wi-Fi on, or decoding gets worse, add a 100 nF capacitor across the receiver's VCC/GND.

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
| Door | cover (garage) | Open, close, stop, and a position slider. State: open, closed, opening, closing, or unknown. |
| Remote | event | Fires `remote_1` … `remote_4` on each learned Smilo press. The `action` attribute is `open`, `close` or `stop`. Use it in automations, e.g. "when remote 1 is used, turn on the garage light". |
| Remote button | select (config) | Hold / Cycle |
| Open time, Close time | number (config) | full travel times, 3–180 s |
| Wi-Fi signal, Uptime, IP address, Firmware | diagnostic sensors | |

- **Position updates are frequent but limited.** While the door moves, the position updates about once a second.
- **An unknown position shows as an unknown state.** Home Assistant then offers both open and close.
- **The device shows unavailable when the bridge goes offline,** through the MQTT last will.
- **Learning and forgetting remotes stay off Home Assistant on purpose,** so an automation can't pair a remote.
- **Entities of the RF-transmitter firmware are removed automatically:** the Door, Up, Down and Stop buttons, Output mode, and Send duration.

Topics, for debugging with `mosquitto_sub -v -t 'smilo-bridge/#'`:
- `smilo-bridge/status`: `online` / `offline`
- `smilo-bridge/door/state`: `open`, `closed`, `opening`, `closing`, `stopped`, or `None` while the position is unknown
- `smilo-bridge/door/position`: `0` … `100` (not sent while unknown)
- `smilo-bridge/state`: JSON with the settings and diagnostics
- `smilo-bridge/event`: one message per Smilo press
- `smilo-bridge/cmd/door`: `OPEN`, `CLOSE`, `STOP`; `smilo-bridge/cmd/position`: `0` … `100`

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
- **Your settings and the position survive.** Learned remotes and settings live in the EEPROM sector, and the position in the filesystem area. Updates touch neither.
- **An update stops the door first.** The bridge stops the motor, stops listening, logs `OTA: 10% … 100%`, then reboots.
- **A failed upload changes nothing.** The bridge keeps running the old firmware.
- **The update page uses the web login.** Its plain HTTP basic auth is fine on a home network, but don't forward it to the internet.
- **Checking the version:** the `version` command, the boot log and the page footer all show the build time.

## Commands

| command | what it does |
|---|---|
| `open` / `close` / `stop` | move the door (`up` / `down` work too) |
| `pos [0-100]` | go to a position in percent; without a number, show the position |
| `door` | one step of open → stop → close → stop, like a remote in cycle mode |
| `setpos 0-100` | tell the bridge where the door is now, without moving it (`setpos 0` = closed) |
| `behavior [hold\|cycle]` | show or set what a remote press does |
| `opentime [s]` / `closetime [s]` | full opening / closing time in seconds, e.g. `opentime 24.5` (default 60) |
| `holdgap [ms]` | hold mode: stop this long after the last Smilo frame (default 500) |
| `learn 1` … `learn 4` | the next Smilo button pressed becomes remote N |
| `forget N` / `clear` | empty one slot / all slots |
| `list` | show remotes, door position and settings |
| `sniff [s]` | receiver health check: edges/s, pulse widths, first remote burst |
| `raw` | dump raw pulse timings of the next Smilo frame |
| `stats` | broken-frame count, ISR overflows, free memory |
| `wifi` / `mqtt` | Wi-Fi / Home Assistant connection status |
| `version` | firmware build time (to confirm an update took) |

## Troubleshooting

- **The door moves the wrong way.** Swap the motor's brown and black wires at the SSRs, with the breaker off.
- **The position drifts.** Measure the open and close times again (setup step 3). Any full open or close puts the position right.
- **"position unknown".** The power went off while the door moved, or the bridge is new. Do one full open or close, or use `setpos 0` / `setpos 100` when you can see where the door is.
- **An SSR's LED lights but the motor doesn't run.** Check the 220 V side first: live on terminal 1, motor wire on terminal 2. If that's right, 3.3 V may not be enough for that SSR; drive it from `VIN` through an NPN transistor.
- **Nothing prints when you press a Smilo key.**
  - Check the receiver wiring and antenna.
  - Run `sniff` and hold the key near the receiver.
  - Run `raw` and press the key. If no dump appears, no KeeLoq header is getting through.
- **`RAW: frame broke after N bits`.** The signal is reaching the receiver but is noisy. Move closer or improve the antenna. If it keeps happening, paste the dump.

## Security note

Someone could capture a Smilo press while jamming your receiver and replay it once later. The bridge only rejects codes it has already seen. Anyone who can open the web page or reach the MQTT broker can also move the door, so keep the web login and the broker password set.

## Host tests

The decoder, the relay controller, the door position logic and the position log have no Arduino dependencies. Run every suite with:

```sh
./firmware/flash.sh test
```

The door test runs a simulated door next to the controller, including a two-hour random-command run and a door that is 8 % slower than its configured travel time. It checks that the estimate stays within 0.1 % of the real door, and that the bridge never reports closed or open when the door isn't. The position log test simulates NOR flash, including power cuts in the middle of a write and of an erase.
