#!/bin/sh
# Places and routes door-controller.kicad_pcb from the schematic, in Docker:
#   1. place_pcb.py           footprints, outline, slots, keep-outs
#   2. route_pcb.py prepare   hand-drawn mains and buck tracks, autorouter fence, sorted export
#   3. Freerouting            low-voltage tracks (one thread: the same result every run)
#   4. route_pcb.py finish    import, cleanup, ground pours and stitching vias
# Then render.sh runs DRC and renders the board.
#
#   ./hardware/tools/route.sh            overwrites door-controller.kicad_pcb, hand edits included
#
# Freerouting's jar is fetched once into hardware/.cache (git-ignored) and
# checked against its published SHA-256. Intermediate files go to hardware/.work.
set -eu
cd "$(dirname "$0")/.."
FR_VERSION=2.5.0
FR_SHA256=f6f51bb02245e8e717f9359bd260cc9c5c0b1bc0acc8b7cb2cd5b8ffeb5de3c7
FR_JAR=.cache/freerouting-$FR_VERSION.jar
PASSES=${PASSES:-60}
kicad() { docker run --rm --platform linux/amd64 -v "$PWD":/w -w /w kicad/kicad:10.0 "$@"; }
java() { docker run --rm -v "$PWD":/w -w /w eclipse-temurin:25-jre java "$@"; }

mkdir -p .cache .work
if [ ! -s "$FR_JAR" ]; then
  curl -fsSL -o "$FR_JAR.part" \
    "https://github.com/freerouting/freerouting/releases/download/v$FR_VERSION/freerouting-$FR_VERSION.jar"
  mv "$FR_JAR.part" "$FR_JAR"
fi
echo "$FR_SHA256  $FR_JAR" | shasum -a 256 -c - >/dev/null || { echo "bad checksum: $FR_JAR" >&2; exit 1; }

kicad sh -c "kicad-cli sch export netlist --format kicadsexpr -o /tmp/door.net door-controller.kicad_sch >/dev/null &&
             python3 tools/place_pcb.py /tmp/door.net &&
             python3 tools/route_pcb.py prepare door-controller.kicad_pcb .work/door.dsn"
java -jar "$FR_JAR" --gui.enabled=false -de .work/door.dsn -do .work/door.ses -mp "$PASSES" -mt 1 >.work/freerouting.log 2>&1 ||
  { tail -20 .work/freerouting.log >&2; exit 1; }
grep -E "Auto-routing stage completed|could not be routed" -A12 .work/freerouting.log | grep -v "^--" | head -20 || true
kicad python3 tools/route_pcb.py finish door-controller.kicad_pcb .work/door.ses 2>&1 | grep -v "memory leak"
