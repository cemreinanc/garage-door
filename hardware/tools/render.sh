#!/bin/sh
# Runs DRC on door-controller.kicad_pcb and renders it in 3D, using KiCad in Docker.
#   ./hardware/tools/render.sh
# The 3D models the board uses are fetched once from KiCad's library into
# hardware/.3dmodels (git-ignored). The DRC report goes to hardware/drc.rpt
# (git-ignored), the renders to hardware/renders/.
set -eu
cd "$(dirname "$0")/.."
IMAGE=kicad/kicad:10.0
MODELS_URL=https://gitlab.com/kicad/libraries/kicad-packages3D/-/raw/master
BOARD=door-controller.kicad_pcb
run() { docker run --rm --platform linux/amd64 -v "$PWD":/w -w /w "$IMAGE" "$@"; }

# Fetch any 3D model the board needs that isn't cached yet.
mkdir -p .3dmodels renders
run python3 -c '
import sys, pcbnew
b = pcbnew.LoadBoard(sys.argv[1])
names = {m.m_Filename for f in b.GetFootprints() for m in f.Models()}
for m in sorted(names):
    if m.startswith("${KICAD10_3DMODEL_DIR}/"):
        print(m.split("}/", 1)[1])
' $BOARD | while read -r model; do
  [ -s ".3dmodels/$model" ] && continue
  mkdir -p ".3dmodels/$(dirname "$model")"
  if ! curl -fsSL -o ".3dmodels/$model" "$MODELS_URL/$model"; then
    rm -f ".3dmodels/$model"
    echo "no 3D model in KiCad's library: $model" >&2
  fi
done

run sh -c "
  kicad-cli pcb drc --severity-all -o drc.rpt $BOARD >/dev/null
  grep -E '^\[' drc.rpt | sed 's/\].*/]/' | sort | uniq -c
  grep -E '^\*\* Found' drc.rpt
  R='kicad-cli pcb render -D KICAD10_3DMODEL_DIR=/w/.3dmodels --quality high --background opaque'
  \$R --side top -w 2400 -h 1840 -o renders/top.png $BOARD >/dev/null
  \$R --perspective --floor --rotate '-38,0,-28' --zoom 0.85 -w 2400 -h 1600 -o renders/iso.png $BOARD >/dev/null
  \$R --perspective --floor --rotate '-38,0,152' --zoom 0.85 -w 2400 -h 1600 -o renders/iso-back.png $BOARD >/dev/null
  \$R --side bottom -w 2400 -h 1840 -o renders/bottom.png $BOARD >/dev/null
"
echo "renders in hardware/renders/"
