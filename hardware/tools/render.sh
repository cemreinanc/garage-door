#!/bin/sh
# Runs DRC on the board and renders it in 3D, using KiCad in Docker.
#   ./hardware/tools/render.sh           DRC + renders of the board as it is
#   ./hardware/tools/render.sh --place   first re-place it from tools/place_pcb.py
#                                        (overwrites hand edits in the .kicad_pcb)
# The 3D models the board uses are fetched once from KiCad's library into
# hardware/.3dmodels (git-ignored). Renders go to hardware/renders/.
set -eu
cd "$(dirname "$0")/.."
IMAGE=kicad/kicad:10.0
MODELS_URL=https://gitlab.com/kicad/libraries/kicad-packages3D/-/raw/master
run() { docker run --rm --platform linux/amd64 -v "$PWD":/w -w /w "$IMAGE" "$@"; }

if [ "${1:-}" = "--place" ]; then
  run sh -c 'kicad-cli sch export netlist --format kicadsexpr -o /tmp/door.net door-controller.kicad_sch >/dev/null &&
             python3 tools/place_pcb.py /tmp/door.net'
fi

# Fetch any 3D model the board needs that isn't cached yet.
mkdir -p .3dmodels renders
run python3 -c '
import pcbnew
b = pcbnew.LoadBoard("door-controller.kicad_pcb")
for m in sorted({m.m_Filename for f in b.GetFootprints() for m in f.Models()}):
    if m.startswith("${KICAD10_3DMODEL_DIR}/"):
        print(m.split("}/", 1)[1])
' | while read -r model; do
  [ -s ".3dmodels/$model" ] && continue
  mkdir -p ".3dmodels/$(dirname "$model")"
  if ! curl -fsSL -o ".3dmodels/$model" "$MODELS_URL/$model"; then
    rm -f ".3dmodels/$model"
    echo "no 3D model in KiCad's library: $model" >&2
  fi
done

run sh -c '
  kicad-cli pcb drc --severity-all -o drc.rpt door-controller.kicad_pcb >/dev/null
  grep -E "^\[" drc.rpt | sed "s/\].*/]/" | sort | uniq -c
  R="kicad-cli pcb render -D KICAD10_3DMODEL_DIR=/w/.3dmodels --quality high --background opaque"
  $R --side top -w 2400 -h 1840 -o renders/top.png door-controller.kicad_pcb >/dev/null
  $R --perspective --floor --rotate "-38,0,-28" --zoom 0.85 -w 2400 -h 1600 -o renders/iso.png door-controller.kicad_pcb >/dev/null
  $R --perspective --floor --rotate "-38,0,152" --zoom 0.85 -w 2400 -h 1600 -o renders/iso-back.png door-controller.kicad_pcb >/dev/null
  $R --side bottom -w 2400 -h 1840 -o renders/bottom.png door-controller.kicad_pcb >/dev/null
'
echo "renders in hardware/renders/"
