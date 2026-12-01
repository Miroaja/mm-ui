#!/bin/bash
# Card drag between two windows on the running Hyprland, on a virtual output
# (hyprctl output create headless), so nothing opens on the real screen.
# The pointer is virtual but Hyprland has one cursor: it moves for a moment.
set -u
build=${1:-build}
[ -n "${HYPRLAND_INSTANCE_SIGNATURE:-}" ] || { echo "skip  no Hyprland session"; exit 0; }
home_monitor=$(hyprctl monitors -j | python3 -I -c 'import json,sys; print([m["name"] for m in json.load(sys.stdin) if m["focused"]][0])')
before=$(hyprctl monitors -j | python3 -I -c 'import json,sys; print(" ".join(sorted(m["name"] for m in json.load(sys.stdin))))')
hyprctl output create headless > /dev/null
sleep 0.5
virtual=$(hyprctl monitors -j | python3 -I -c '
import json,sys
old=set(sys.argv[1].split())
print([m["name"] for m in json.load(sys.stdin) if m["name"] not in old][0])' "$before")
cleanup() {
  hyprctl dispatch "hl.dsp.focus({ monitor = \"$home_monitor\" })" > /dev/null
  hyprctl output remove "$virtual" > /dev/null
}
trap cleanup EXIT
hyprctl dispatch "hl.dsp.focus({ monitor = \"$virtual\" })" > /dev/null
log=$(mktemp)
SDL_VIDEODRIVER=wayland "$build/probe" --card-share --windows 2 --seconds 16 > "$log" 2>&1 &
probe_pid=$!
sleep 5
width=$(hyprctl monitors -j | python3 -I -c 'import json,sys; print(max(m["x"]+m["width"] for m in json.load(sys.stdin)))')
height=$(hyprctl monitors -j | python3 -I -c 'import json,sys; print(max(m["y"]+m["height"] for m in json.load(sys.stdin)))')
points=$(hyprctl clients -j | python3 -I -c '
import json,sys
w,h=int(sys.argv[1]),int(sys.argv[2])
c={x["title"]:x for x in json.load(sys.stdin) if x["class"]=="mm-ui"}
t=c["tools"]; p=c["probe 2"]
a=(t["at"][0]+52,t["at"][1]+19); b=(p["at"][0]+236,p["at"][1]+257)
f=lambda q:(round(q[0]*1280/w),round(q[1]*800/h))
print(*f(a),*f(b))' "$width" "$height")
# shellcheck disable=SC2086
"$build/vp" drag $points > /dev/null 2>&1
wait "$probe_pid"
result=$(grep -o "share: windows=[0-9]* panels in the first=[-0-9]* in the second=[-0-9]*" "$log" | tail -1)
rm -f "$log"
if [ "$result" = "share: windows=2 panels in the first=0 in the second=1" ]; then
  echo "pass  hyprland card drop moves the panel to the other window"
else
  echo "FAIL  hyprland card drop: '$result'"; exit 1
fi
