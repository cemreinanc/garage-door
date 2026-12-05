#!/usr/bin/env bash
# Build, upload and monitor the Smilo bridge on a NodeMCU (ESP8266) from macOS.
#
#   ./firmware/flash.sh            compile + upload + open serial monitor
#   ./firmware/flash.sh build      compile only
#   ./firmware/flash.sh upload     compile + upload
#   ./firmware/flash.sh monitor    serial monitor only (Ctrl-C to quit)
#   ./firmware/flash.sh ota        compile + upload over Wi-Fi (no USB cable)
#   ./firmware/flash.sh test       run the host-side tests
#   ./firmware/flash.sh ports      list candidate serial ports
#
# Environment overrides:
#   PORT=/dev/cu.usbserial-1410   pick the serial port (auto-detected otherwise)
#   UPLOAD_BAUD=115200            slower upload if a clone board fails at 460800
#   HOST=192.168.1.130            OTA target (default: <BRIDGE_HOSTNAME>.local)
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
SKETCH="$HERE/smilo_bridge"
FQBN="esp8266:esp8266:nodemcuv2"
CORE_URL="https://arduino.esp8266.com/stable/package_esp8266com_index.json"
UPLOAD_BAUD="${UPLOAD_BAUD:-460800}"
MONITOR_BAUD=115200

die() { printf '\033[31m%s\033[0m\n' "$*" >&2; exit 1; }
info() { printf '\033[36m==> %s\033[0m\n' "$*"; }

need_cli() {
  if ! command -v arduino-cli >/dev/null 2>&1; then
    die "arduino-cli not found. Install it with:  brew install arduino-cli"
  fi
}

need_core() {
  if ! arduino-cli core list 2>/dev/null | grep -q '^esp8266:esp8266'; then
    info "Installing the ESP8266 board package (one time, ~150 MB)..."
    arduino-cli core update-index --additional-urls "$CORE_URL"
    arduino-cli core install esp8266:esp8266 --additional-urls "$CORE_URL"
  fi
}

# NodeMCU boards use a CH340 or CP2102 USB-serial chip; macOS's built-in
# drivers expose both as /dev/cu.usbserial-*. Older third-party drivers use
# the other names.
candidate_ports() {
  ls /dev/cu.usbserial-* /dev/cu.wchusbserial* /dev/cu.SLAB_USBtoUART* \
     /dev/cu.usbmodem* 2>/dev/null || true
}

pick_port() {
  if [[ -n "${PORT:-}" ]]; then
    [[ -e "$PORT" ]] || die "PORT=$PORT does not exist."
    echo "$PORT"
    return
  fi
  local ports
  ports="$(candidate_ports)"
  local n
  n="$(printf '%s' "$ports" | grep -c . || true)"
  if [[ "$n" -eq 0 ]]; then
    die "No NodeMCU found. Check:
  - the USB cable carries data (many micro-USB cables are charge-only)
  - the board's LED flickers when plugged in
  - if using a USB-C hub/adapter, try another port
Then run:  $0 ports"
  elif [[ "$n" -gt 1 ]]; then
    die "Several serial ports found; choose one with PORT=...:
$ports"
  fi
  echo "$ports"
}

# Libraries the sketch uses (PubSubClient for Home Assistant / MQTT).
need_libs() {
  if ! arduino-cli lib list 2>/dev/null | grep -q '^PubSubClient '; then
    info "Installing the PubSubClient library (one time)..."
    arduino-cli lib install "PubSubClient@2.8"
  fi
}

wifi_note() {
  if [[ -f "$SKETCH/secrets.h" ]]; then
    if grep -qE '^[[:space:]]*#define[[:space:]]+MQTT_HOST' "$SKETCH/secrets.h"; then
      info "Wi-Fi on, Home Assistant MQTT on (secrets.h found)"
    else
      info "Wi-Fi on, MQTT off: add MQTT_HOST to secrets.h for Home Assistant"
    fi
  else
    info "Wi-Fi off. To enable: cp firmware/smilo_bridge/secrets.example.h firmware/smilo_bridge/secrets.h"
  fi
}

build() {
  need_cli
  need_core
  need_libs
  wifi_note
  info "Compiling for NodeMCU 1.0 ($FQBN)..."
  arduino-cli compile --fqbn "$FQBN" --warnings default "$SKETCH"
}

upload() {
  need_cli
  need_core
  need_libs
  local port
  port="$(pick_port)"
  wifi_note
  info "Compiling and uploading to $port at $UPLOAD_BAUD baud..."
  arduino-cli compile --fqbn "$FQBN" --board-options "baud=$UPLOAD_BAUD" \
    --upload --port "$port" "$SKETCH" ||
    die "Upload failed. Try: UPLOAD_BAUD=115200 $0 upload
If it still fails, hold the board's FLASH button while the upload starts."
}

monitor() {
  need_cli
  local port
  port="$(pick_port)"
  info "Serial monitor on $port at $MONITOR_BAUD baud. Type 'help' + Enter. Ctrl-C to quit."
  arduino-cli monitor --port "$port" --config "baudrate=$MONITOR_BAUD"
}

# Read a #define "..." string from secrets.h (empty if missing).
secret() {
  sed -nE "s/^[[:space:]]*#define[[:space:]]+$1[[:space:]]+\"(.*)\".*/\1/p" "$SKETCH/secrets.h" | head -1
}

# curl with the web login passed on stdin (-K -), so the password never shows
# up in the process list. IPv4 only: macOS also asks mDNS for an IPv6 address,
# which the ESP8266 never answers, and that stalls every .local lookup by 5 s.
curl_auth() {
  local user pass
  user="$(secret WEB_USER)"
  pass="$(secret WEB_PASS)"
  if [[ -n "$pass" ]]; then
    user="${user//\\/\\\\}"; user="${user//\"/\\\"}"
    pass="${pass//\\/\\\\}"; pass="${pass//\"/\\\"}"
    printf 'user = "%s:%s"\n' "${user:-admin}" "$pass" | curl -4 -K - "$@"
  else
    curl -4 "$@"
  fi
}

# The bridge's /status JSON (empty if unreachable).
remote_status() {
  curl_auth -s --max-time 4 "http://$1/status" 2>/dev/null || true
}

# One field from that JSON: json_field <name> <json>.
json_field() {
  printf '%s' "$2" | sed -nE "s/.*\"$1\":\"?([^\",}]*)\"?.*/\1/p"
}

ota() {
  need_cli
  need_core
  need_libs
  [[ -f "$SKETCH/secrets.h" ]] ||
    die "OTA needs Wi-Fi: create firmware/smilo_bridge/secrets.h and flash once over USB first."
  local host name out bin st before_build before_md5 before_up local_md5 resp t0 now
  name="$(secret BRIDGE_HOSTNAME)"
  host="${HOST:-${name:-smilo-bridge}.local}"

  info "Checking the bridge at http://$host/ ..."
  st="$(remote_status "$host")"
  before_build="$(json_field build "$st")"
  [[ -n "$before_build" ]] || die "Can't reach http://$host/status (wrong host, wrong password, or the
running firmware predates OTA: flash once over USB). Try HOST=<ip> $0 ota"
  before_md5="$(json_field md5 "$st")"
  before_up="$(json_field up "$st")"
  info "Running build: $before_build${before_md5:+ (md5 ${before_md5:0:8})}"

  out="$(mktemp -d)"
  wifi_note
  info "Compiling for NodeMCU 1.0 ($FQBN)..."
  arduino-cli compile --fqbn "$FQBN" --warnings default --output-dir "$out" "$SKETCH" >/dev/null
  bin="$out/smilo_bridge.ino.bin"
  [[ -f "$bin" ]] || die "Build produced no .bin in $out"
  local_md5="$(md5 -q "$bin")"

  if [[ "$before_md5" == "$local_md5" && -z "${FORCE:-}" ]]; then
    rm -rf "$out"
    info "The bridge already runs exactly this firmware (md5 ${local_md5:0:8}). Nothing to upload (FORCE=1 to upload anyway)."
    return
  fi

  info "Uploading $(( $(stat -f%z "$bin") / 1024 )) KB over Wi-Fi (md5 ${local_md5:0:8})..."
  resp="$(curl_auth -sS --max-time 180 -F "firmware=@$bin" "http://$host/update" 2>&1)" ||
    die "Upload failed: $resp"
  rm -rf "$out"
  [[ "$resp" == *"Update Success"* ]] || die "Bridge refused the update: $resp"

  # Success = the running image's md5 matches the file we sent. Firmware from
  # before the md5 field can only show that it rebooted into a new build.
  info "Uploaded. Waiting for the bridge to reboot..."
  t0="$(date +%s)"
  while :; do
    sleep 2
    now="$(date +%s)"
    st="$(remote_status "$host")"
    local md5 build up
    md5="$(json_field md5 "$st")"
    build="$(json_field build "$st")"
    up="$(json_field up "$st")"
    if [[ -n "$md5" && "$md5" == "$local_md5" ]]; then
      info "Done. Running the new firmware: build $build, md5 ${md5:0:8} matches the upload."
      return
    fi
    if [[ -n "$up" && "$up" -le $(( now - t0 + 5 )) ]]; then  # it has rebooted
      if [[ -z "$md5" ]]; then
        if [[ "$build" != "$before_build" ]]; then
          info "Done. Rebooted into build $build."
          return
        fi
      else
        die "The bridge rebooted, but its firmware md5 (${md5:0:8}) isn't the uploaded one (${local_md5:0:8})."
      fi
    fi
    (( now - t0 < 60 )) || die "The bridge didn't come back within 60 s. Check the serial log (was ${before_up:-?} s up before)."
  done
}

host_tests() {
  local out
  out="$(mktemp -d)"
  info "Host tests"
  clang++ -std=c++17 -Wall -Wextra -O1 "$HERE/test/decoder_test.cpp" -o "$out/kq_test"
  clang++ -std=c++17 -Wall -Wextra -O1 "$HERE/test/relay_test.cpp" -o "$out/relay_test"
  clang++ -std=c++17 -Wall -Wextra -O1 "$HERE/test/door_test.cpp" -o "$out/door_test"
  clang++ -std=c++17 -Wall -Wextra -O1 "$HERE/test/pos_log_test.cpp" -o "$out/pos_log_test"
  printf 'KeeLoq decoder:   '; "$out/kq_test" | tail -1
  printf 'relay controller: '; "$out/relay_test" | tail -1
  printf 'door position:    '; "$out/door_test" | tail -1
  printf 'position log:     '; "$out/pos_log_test" | tail -1
  rm -rf "$out"
}

case "${1:-all}" in
  build) build ;;
  upload) upload ;;
  monitor) monitor ;;
  ota) ota ;;
  test) host_tests ;;
  ports)
    echo "Candidate NodeMCU ports:"
    candidate_ports | sed 's/^/  /'
    [[ -n "$(candidate_ports)" ]] || echo "  (none — plug the board in with a data USB cable)"
    ;;
  all)
    upload
    monitor
    ;;
  *) die "unknown command '$1' (use: build | upload | monitor | ota | test | ports)" ;;
esac
