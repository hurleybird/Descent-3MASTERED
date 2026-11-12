#!/bin/bash
# Temporal-noise test for the AO blur variants. Captures a run of consecutive
# AO-only frames per case; analyse with renderer-ao-temporal-analyze.py.
#
#   renderer-ao-temporal-test.sh <runtime-dir> <output-root> [save] [width] [height]
#
# <runtime-dir> must be a short path (the game rejects arguments over 99 bytes)
# containing the executable, HOGs and a savegame/ folder. Seeds are read from
# C:/tmp/D3RendererVerification/seeds.
#
# Methods: sep  = separable 13+13-tap bilateral blur (default path)
#          dual = -scene-ao-dual-blur 2
#          hex  = -scene-ao-hex-blur (540p reference, two extra passes)
# Cases:   static = fixed camera. Whatever varies is sampling noise.
#          phase  = fixed camera, reduced sampling grid slid by a new sub-texel
#                   offset every frame (-scene-ao-grid-phase-probe). The ideal
#                   output is constant, so the excess over "static" is exactly
#                   the shimmer a moving camera causes on a reduced grid.
#                   Not applicable to sep, which has no reduced grid.
#          slow   = steady turn, about 0.3 px/frame at 2160p.
#          medium = steady turn, about 2.6 px/frame at 2160p.
# Each case runs with temporal accumulation as configured (t1) and disabled
# (t0, -scene-ao-temporal-blend-probe 0), which shows what the spatial filter
# alone leaves, as after a disocclusion or history reset.
set -u
RUNTIME=${1:?runtime dir}; OUT=${2:?output root}
SAVE=${3:-saveg003}; W=${4:-3840}; H=${5:-2160}
# Well after load: AO history is not established for the first couple of
# hundred frames of these saves, which would swamp every case with noise.
FIRST=400; LAST=431
SEEDS=C:/tmp/D3RendererVerification/seeds
win() { cygpath -w "$1"; }
cp "$SEEDS/savegame/$SAVE" "$SEEDS/savegame/$SAVE.cnt" "$RUNTIME/savegame/"
run() { # tag, extra args...
    local tag=$1; shift
    local dir="$OUT/$tag"
    rm -rf "$dir"; mkdir -p "$dir"
    cp "$SEEDS/Jeff.plt" "$RUNTIME/"
    ( cd "$RUNTIME" && DESCENT3MASTERED_CAPTURE_LOG="$(win "$dir")\\capture.log" timeout 300 "./Descent 3MASTERED.exe" \
        -background -windowed -nosound -nomusic -setdir "$(win "$RUNTIME")" -pilot Jeff \
        -loadgame "$(win "$RUNTIME")\\savegame\\$SAVE" -capture-frame $((LAST+1)) -capture-dt 0.016666667 -capture-seed 12345 \
        -capture-headlight -capture-output "$(win "$dir")\\f.png" -render-resolution $W $H \
        -perpixellighting -nomotionblur -ao -nobloom -ssaa 1 -msaa 0 -limitframe 0 \
        -scene-inspection -scene-cockpit-probe -scene-reticle-probe -scene-hud-probe \
        -scene-ao-debug-probe -capture-series-from $FIRST -capture-series-until $LAST -capture-series-stride 1 "$@" >/dev/null 2>&1 )
    echo "$tag: $(ls "$dir" | grep -c frame) frames"
}
for method in sep dual hex; do
    case $method in sep) M="";; dual) M="-scene-ao-dual-blur 2";; hex) M="-scene-ao-hex-blur";; esac
    for temporal in t1 t0; do
        T=""; [ $temporal = t0 ] && T="-scene-ao-temporal-blend-probe 0"
        run "$method-static-$temporal" $M $T
        [ $method != sep ] && run "$method-phase-$temporal" $M $T -scene-ao-grid-phase-probe
        run "$method-slow-$temporal" $M $T -capture-heading -capture-heading-from 340 -capture-input-scale 0.0025
        run "$method-medium-$temporal" $M $T -capture-heading -capture-heading-from 340 -capture-input-scale 0.02
    done
done
