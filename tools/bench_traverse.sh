#!/bin/bash
# Streaming / traversal benchmark. Teleports the player through a fixed list of fast-travel points
# and records frame-time statistics for the seconds after each jump, when the world around the new
# position streams in. Run in a level (tools/enter_level.sh). Usage: bench_traverse.sh [label] [seconds=8]
# Output: build/bench_<label>.tsv and a summary line. Compare runs with the same save and settings.
cd "$(dirname "$0")/.."
H=build/hfctl.exe
LABEL=${1:-run}
SECS=${2:-8}
OUT=build/bench_$LABEL.tsv
# name x y z  (FastTravelDestination entities of the philly level, spread west -> east and back)
POINTS="Beam_RZ_To_Hub 282 769 18
RZEntry_FastTravel 843 810 47
FastTravel_LauncherMissionCollab 1179 1394 51
FastTravelDestination_HeathersLab 1367 1524 54
FastTravel_RZ_To_YZ_Section4 1627 681 47
RZEntry_FastTravel 843 810 47
Beam_YZ_To_Hub_First_Time 122 624 32
warehouse_start 720 924 51"
printf "point\tframes\tavg_ms\tp99_ms\tmax_ms\tover33\tover50\tover100\n" > "$OUT"
tot33=0; tot100=0; worst=0
while read -r name x y z; do
  $H player setpos $x $y $z >/dev/null
  $H perf reset >/dev/null
  sleep "$SECS"
  S=$($H perf)
  g() { echo "$S" | grep "^$1=" | cut -d= -f2; }
  printf "%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\n" "$name" "$(g frames)" "$(g avg_ms)" "$(g p99_ms)" "$(g max_ms)" "$(g frames_over_33ms)" "$(g frames_over_50ms)" "$(g frames_over_100ms)" >> "$OUT"
  tot33=$((tot33 + $(g frames_over_33ms))); tot100=$((tot100 + $(g frames_over_100ms)))
  m=$(g max_ms); worst=$(awk -v a="$worst" -v b="$m" 'BEGIN{print (b>a)?b:a}')
done <<< "$POINTS"
column -t -s$'\t' "$OUT" 2>/dev/null || cat "$OUT"
echo "summary[$LABEL]: frames_over_33ms=$tot33 frames_over_100ms=$tot100 worst_frame_ms=$worst"
