#!/bin/sh
# The tests that need windows, run in a headless sway of their own. Nothing
# is shown on a real screen and no window of a running session is touched.
# `make windows` runs it.
#
# Needs: sway, a Vulkan device, and build/probe, build/demo (make demo).

set -u
cd "$(dirname "$0")/.." || exit 1
BUILD=${BUILD:-build}
runtime=${XDG_RUNTIME_DIR:?XDG_RUNTIME_DIR is not set}
work=$(mktemp -d)
failed=0
sway_pid=
# Windows of this app id that the real session had before (a demo that the user runs is not a stray).
: > "$work/known"
if command -v hyprctl >/dev/null 2>&1 && [ -n "${HYPRLAND_INSTANCE_SIGNATURE:-}" ]; then
  WAYLAND_DISPLAY= hyprctl clients 2>/dev/null | awk '/^Window /{w=$0} /class: mm-ui/{print w}' | sort > "$work/known"
fi

cleanup() {
  if [ -n "$sway_pid" ]; then
    kill "$sway_pid" 2>/dev/null
    sleep 0.5
    kill -9 "$sway_pid" 2>/dev/null
  fi
  rm -rf "$work"
}
trap cleanup EXIT INT TERM

command -v sway >/dev/null || { echo "windows: sway is not installed"; exit 2; }
[ -x "$BUILD/probe" ] && [ -x "$BUILD/demo" ] || { echo "windows: run make demo first"; exit 2; }

printf '%s\n' 'output HEADLESS-1 resolution 1280x800 position 0 0 scale 1' \
  'for_window [title="^grip$"] floating enable' > "$work/sway.conf"
before=$(ls "$runtime" | grep -E '^wayland-[0-9]+$' | sort)
env -u HYPRLAND_INSTANCE_SIGNATURE -u WAYLAND_DISPLAY -u SWAYSOCK \
  WLR_BACKENDS=headless WLR_LIBINPUT_NO_DEVICES=1 \
  sway -c "$work/sway.conf" > "$work/sway.log" 2>&1 &
sway_pid=$!

display=
for _ in $(seq 50); do
  sleep 0.1
  now=$(ls "$runtime" | grep -E '^wayland-[0-9]+$' | sort)
  display=$(printf '%s\n%s\n' "$before" "$now" | sort | uniq -u | head -1)
  [ -n "$display" ] && break
done
[ -n "$display" ] || { echo "windows: sway did not start"; cat "$work/sway.log"; exit 2; }
export WAYLAND_DISPLAY=$display
export SDL_VIDEODRIVER=wayland
export SWAYSOCK=$(ls "$runtime" | grep -E "^sway-ipc\..*\.$sway_pid\.sock$" | head -1)
[ -n "$SWAYSOCK" ] && SWAYSOCK=$runtime/$SWAYSOCK
echo "windows: headless sway on $display"

# Every test below runs under the validation layer. Messages fail the test.
export VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation

# expect NAME 'text that must be in the output' command...
expect() {
  name=$1
  needle=$2
  shift 2
  out=$(timeout 60 "$@" 2>&1)
  code=$?
  if printf '%s\n' "$out" | grep -qE "Validation (Error|Warning)|VUID-"; then
    echo "  FAIL  $name (validation layer)"
    printf '%s\n' "$out" | grep -E "Validation|VUID-" | head -2 | sed 's/^/        /'
    failed=$((failed + 1))
  elif printf '%s\n' "$out" | grep -qF -- "have the same id"; then
    echo "  FAIL  $name (two nodes with the same id)"
    printf '%s\n' "$out" | grep -F "same id" | head -2 | sed 's/^/        /'
    failed=$((failed + 1))
  elif [ "$code" -eq 0 ] && printf '%s\n' "$out" | grep -qF -- "$needle"; then
    echo "  pass  $name"
  else
    echo "  FAIL  $name (exit $code, wanted: $needle)"
    printf '%s\n' "$out" | tail -4 | sed 's/^/        /'
    failed=$((failed + 1))
  fi
}

expect "pixel check"                  "matches the theme"                               "$BUILD/probe" --verify
expect "two windows draw"             "exit-ok"                                         sh -c "$BUILD/probe --windows 2 --frames 20 >/dev/null && echo exit-ok"
expect "window opened and closed by the loop" "spawned=1 child frames=10 child open=0 windows left=1" "$BUILD/probe" --spawn --frames 40
expect "fake file dialog answers once, duplicate refused" "started=1 duplicate refused=1" "$BUILD/probe" --file-dialog --seconds 1
expect "pane place kept between runs" "layout-kept" sh -c "$BUILD/probe --pane-at 100 80 --layout-file $work/layouts.txt --frames 8 >/dev/null; $BUILD/probe --pane-at 10 10 --layout-file $work/layouts.txt --frames 8 >/dev/null; head -1 $work/layouts.txt | grep -q mm-layouts && grep -q ' 100 80 ' $work/layouts.txt && echo layout-kept"
expect "pane torn off, window closed" "tear: windows after the drag=2, after closing the new window=1" "$BUILD/probe" --tear --frames 40
expect "pane torn off, double click"  "tear: windows after the drag=2, after closing the new window=1" "$BUILD/probe" --tear --redock --frames 40
expect "fit window"                   "alpha=1"                                         "$BUILD/probe" --fit --frames 10 --log-frames
expect "resize grip grows a floating fit window" "grip: window 120x52 before, 210x102 after the drag" "$BUILD/probe" --grip --seconds 3
# The same grip, and the bar of a card, through the window system: a virtual
# pointer (build/vp) presses them, sway resizes and moves (SDL hit testing).
# compositor() NAME PATTERN prints what the window did; skipped without build/vp.
if [ -x "$BUILD/vp" ]; then
  geometry() {
    swaymsg -t get_tree | python3 -I -c '
import json,sys
def walk(n):
    if n.get("name")=="grip" and n.get("pid"): r=n["rect"]; print(r["x"],r["y"],r["width"],r["height"])
    for c in n.get("nodes",[])+n.get("floating_nodes",[]): walk(c)
walk(json.load(sys.stdin))'
  }
  "$BUILD/probe" --grip-hold --seconds 8 > "$work/hold.log" 2>&1 &
  hold_pid=$!
  sleep 2.5
  set -- $(geometry)
  gx=$1; gy=$2; gw=$3; gh=$4
  if [ -z "$gw" ]; then
    echo "  FAIL  compositor resize: the window did not appear"; failed=$((failed + 1))
  else
    "$BUILD/vp" drag $((gx + gw - 5)) $((gy + gh - 5)) $((gx + gw + 85)) $((gy + gh + 45))
    sleep 0.5
    set -- $(geometry)
    if [ "$3" -ge $((gw + 80)) ] && [ "$4" -ge $((gh + 40)) ]; then
      echo "  pass  grip pressed: the compositor resizes the window (${gw}x${gh} to ${3}x${4})"
    else
      echo "  FAIL  compositor resize (${gw}x${gh} to ${3}x${4})"; failed=$((failed + 1))
    fi
    gx=$1; gy=$2
    "$BUILD/vp" drag $((gx + 30)) $((gy + 15)) $((gx + 130)) $((gy + 75))
    sleep 0.5
    set -- $(geometry)
    if [ "$1" -ge $((gx + 90)) ] && [ "$2" -ge $((gy + 50)) ]; then
      echo "  pass  drag region pressed: the compositor moves the window (${gx},${gy} to ${1},${2})"
    else
      echo "  FAIL  compositor move (${gx},${gy} to ${1},${2})"; failed=$((failed + 1))
    fi
  fi
  kill "$hold_pid" 2>/dev/null
  wait "$hold_pid" 2>/dev/null
else
  echo "  skip  compositor resize and move (build/vp is not built)"
fi
expect "glass panels"                 "alpha=1"                                         "$BUILD/probe" --glass --pane --frames 10 --log-frames
expect "text and colour emoji (glyph quads)" "alpha=1"                       "$BUILD/probe" --text --frames 20 --log-frames
# Layer surfaces (wlr-layer-shell, sway has it): a 28 high bar at the top, as wide
# as the output, with an exclusive zone. The usable area of the workspace loses
# the zone, the frame of the surface is the bar, and its pixels are the colour
# it draws. SDL gives the surface its scale like for a window.
"$BUILD/probe" --layer --dump "$work/layer" --dump-after 1.0 --seconds 5 > "$work/layer.log" 2>&1 &
layer_pid=$!
sleep 3
usable=$(swaymsg -t get_workspaces | python3 -I -c '
import json,sys
w=[x for x in json.load(sys.stdin) if x["focused"]][0]["rect"]
print(w["y"], w["height"])')
wait "$layer_pid"
layer_code=$?
layer_frame=$(head -1 "$work/layer.layer" 2>/dev/null)
layer_pixel=$(python3 -I -c '
import sys
d=open(sys.argv[1],"rb").read(); nl=d.index(b"\n"); w,h=map(int,d[:nl].split())
i=((h//2)*w+700)*4; print(d[nl+1+i+2], d[nl+1+i+1], d[nl+1+i])' "$work/layer.layer" 2>/dev/null)
if grep -qE "Validation (Error|Warning)|VUID-" "$work/layer.log"; then
  echo "  FAIL  layer bar (validation layer)"; failed=$((failed + 1))
elif [ "$layer_code" -eq 0 ] && [ "$usable" = "28 772" ] && [ "$layer_frame" = "1280 28" ] && [ "$layer_pixel" = "255 0 0" ]; then
  echo "  pass  layer bar: exclusive zone 28, frame 1280x28, red"
else
  echo "  FAIL  layer bar (exit $layer_code, usable '$usable', frame '$layer_frame', pixel '$layer_pixel')"
  failed=$((failed + 1))
fi
# The input region of an overlay that covers the output: sent as the rectangle
# of its one button (seen in the protocol), not the whole surface.
region_log=$(WAYLAND_DEBUG=client timeout 30 "$BUILD/probe" --layer-nodes --frames 20 2>&1)
if printf '%s\n' "$region_log" | grep -q "set_input_region" && printf '%s\n' "$region_log" | grep -qE "wl_region[#@][0-9]+\.add\(100, 100, 80, 30\)"; then
  echo "  pass  layer overlay: the input region is the rectangle of its button"
else
  echo "  FAIL  layer overlay: the input region is not the rectangle of its button"
  printf '%s\n' "$region_log" | grep -E "set_input_region|wl_region" | head -4 | sed 's/^/        /'
  failed=$((failed + 1))
fi
for level in background bottom overlay; do
  expect "layer surface at level $level" "window=1280x28" "$BUILD/probe" --layer "$level" --frames 20 --log-frames
done
# Without ext-background-effect-v1 (sway has none) a compositor blur is ignored.
expect "layer with a compositor blur node, no protocol" "window=1280x28"          "$BUILD/probe" --layer-blur --frames 20 --log-frames
swaymsg output HEADLESS-1 scale 2 > /dev/null
sleep 0.5
expect "layer bar at scale 2"         "window=640x28 fb=1280x56"                        "$BUILD/probe" --layer --frames 20 --log-frames
swaymsg output HEADLESS-1 scale 1.5 > /dev/null
sleep 0.5
expect "layer bar at scale 1.5"       "scale=3/2"                                       "$BUILD/probe" --layer --frames 20 --log-frames
swaymsg output HEADLESS-1 scale 1 > /dev/null
sleep 0.5
# Keyboard modes: the request that the compositor gets (a seat without a
# keyboard cannot show which surface has the focus).
for mode in "exclusive 1" "on_demand 2"; do
  set -- $mode
  kb_log=$(WAYLAND_DEBUG=client timeout 30 "$BUILD/probe" --layer --layer-keyboard "$1" --frames 10 2>&1)
  if printf '%s\n' "$kb_log" | grep -q "set_keyboard_interactivity($2)"; then
    echo "  pass  layer keyboard mode $1"
  else
    echo "  FAIL  layer keyboard mode $1: no set_keyboard_interactivity($2)"; failed=$((failed + 1))
  fi
done
# Key delivery through a virtual keyboard (build/vk): keys typed into a text field
# of the bar. exclusive: the bar gets the keyboard at once. on_demand: only after
# a click on it. none: never (the tiled window has the focus).
if [ -x "$BUILD/vk" ] && [ -x "$BUILD/vp" ]; then
  key_test() {  # mode, clicks (yes or no), what must have been typed
    "$BUILD/probe" --layer --layer-text --layer-keyboard "$1" --seconds 6 > "$work/keys.log" 2>&1 &
    key_pid=$!
    sleep 2
    "$BUILD/vk" Tab a b c > /dev/null 2>&1
    sleep 0.3
    if [ "$2" = yes ]; then
      "$BUILD/vp" move 600 10 > /dev/null 2>&1; "$BUILD/vp" press > /dev/null 2>&1; "$BUILD/vp" release > /dev/null 2>&1
      sleep 0.3
      "$BUILD/vk" Tab x y z > /dev/null 2>&1
    fi
    wait "$key_pid"
    typed=$(grep -o "typed '[a-z]*'" "$work/keys.log" | tail -1)
    if [ "$typed" = "$3" ]; then
      echo "  pass  layer keys, $1${2:+ (click: $2)}: ${3:-nothing typed}"
    else
      echo "  FAIL  layer keys, $1 (click: $2): '$typed', wanted '$3'"; failed=$((failed + 1))
    fi
  }
  key_test exclusive no "typed 'abc'"
  key_test none no ""
  key_test on_demand yes "typed 'xyz'"
else
  echo "  skip  layer keys (build/vk or build/vp is not built)"
fi
# A context menu 4 units from the corner of its window does not fit: it is an
# OS popup window (xdg_popup, get_popup in the protocol), the compositor keeps
# it on the display, and it closes on an item, Escape, or a press in the parent.
# The item is clicked with the virtual pointer (the popup sits at the corner of
# the output). Needs build/vk and build/vp.
if [ -x "$BUILD/vk" ] && [ -x "$BUILD/vp" ]; then
  popup_test() {  # NAME, action, what the log must have
    WAYLAND_DEBUG=client "$BUILD/probe" --popup-os --seconds 6 > "$work/popup.log" 2>&1 &
    popup_pid=$!
    sleep 2
    case "$2" in
      escape) "$BUILD/vk" Escape > /dev/null 2>&1 ;;
      outside) "$BUILD/vp" drag 300 300 300 300 > /dev/null 2>&1 ;;
      item) "$BUILD/vp" drag 1200 722 1200 722 > /dev/null 2>&1 ;;
    esac
    wait "$popup_pid"
    if grep -qE "Validation (Error|Warning)|VUID-" "$work/popup.log"; then
      echo "  FAIL  os popup, $1 (validation layer)"; failed=$((failed + 1))
    elif ! grep -q "get_popup" "$work/popup.log"; then
      echo "  FAIL  os popup, $1: no xdg_popup in the protocol"; failed=$((failed + 1))
    elif grep -q "popup: windows while open=2" "$work/popup.log" && grep -q "$3" "$work/popup.log" &&
         grep -q "popup: windows after close=1" "$work/popup.log"; then
      echo "  pass  os popup, $1"
    else
      echo "  FAIL  os popup, $1: wanted $3"; grep "popup:" "$work/popup.log" | sed 's/^/        /'; failed=$((failed + 1))
    fi
  }
  popup_test "item click closes it" item "popup: closed item='one'"
  popup_test "Escape closes it" escape "popup: closed item=''"
  popup_test "a press in the parent closes it" outside "popup: closed item=''"
else
  echo "  skip  os popup (build/vk or build/vp is not built)"
fi
# A card is dragged onto the dock space of its window by a drag of the window
# system (wl_data_device, MM_UI_DND): the compositor tells the window where the
# pointer is, so the preview shows and the drop docks the panel. Needs build/vp
# (drops that must not dock are in test_card_dock).
if [ -x "$BUILD/vp" ]; then
  card_test() {  # NAME TARGET_X TARGET_Y WANTED
    "$BUILD/probe" --card-dock --seconds 14 > "$work/card.log" 2>&1 &
    card_pid=$!
    sleep 4
    card=$(swaymsg -t get_tree | python3 -I -c '
import json,sys
def walk(n):
    if n.get("name") == "tools" and n.get("type") == "floating_con":
        r = n["rect"]; print(r["x"] + r["width"] // 2, r["y"] + 19); return True
    return any(walk(c) for c in n.get("nodes", []) + n.get("floating_nodes", []))
walk(json.load(sys.stdin))')
    # shellcheck disable=SC2086
    "$BUILD/vp" drag $card "$2" "$3" > /dev/null 2>&1
    wait "$card_pid"
    result=$(grep -o "card: windows=[0-9]* panels in the tree=[0-9]*" "$work/card.log" | tail -1)
    if [ "$result" = "$4" ]; then
      echo "  pass  card drop, $1"
    else
      echo "  FAIL  card drop, $1: '$result', wanted '$4'"; failed=$((failed + 1))
    fi
  }
  card_test "on the dock space docks the panel" 200 400 "card: windows=1 panels in the tree=1"
  # A panel that can change windows: the card of window 1 dropped on the dock
  # space of window 2 (the panel moves to its tree).
  card_share_test() {
    "$BUILD/probe" --card-share --windows 2 --seconds 14 > "$work/share.log" 2>&1 &
    share_pid=$!
    sleep 5
    points=$(swaymsg -t get_tree | python3 -I -c '
import json,sys
card = target = None
def walk(n):
    global card, target
    if n.get("name") == "tools" and n.get("type") == "floating_con":
        r = n["rect"]; card = (r["x"] + r["width"] // 2, r["y"] + 19)
    if n.get("name") == "probe 2":
        r = n["rect"]; target = (r["x"] + r["width"] // 2, r["y"] + r["height"] // 2)
    for c in n.get("nodes", []) + n.get("floating_nodes", []):
        walk(c)
walk(json.load(sys.stdin))
if card and target: print(*card, *target)')
    # shellcheck disable=SC2086
    "$BUILD/vp" drag $points > /dev/null 2>&1
    wait "$share_pid"
    result=$(grep -o "share: windows=[0-9]* panels in the first=[-0-9]* in the second=[-0-9]*" "$work/share.log" | tail -1)
    if [ "$result" = "share: windows=2 panels in the first=0 in the second=1" ]; then
      echo "  pass  card drop, on the dock space of another window moves the panel"
    else
      echo "  FAIL  card drop in another window: '$result' (points '$points')"; failed=$((failed + 1))
    fi
  }
  card_share_test
else
  echo "  skip  card drop (build/vp is not built)"
fi
# The zone follows the height of the bar when the content changes (28, then 56).
"$BUILD/probe" --layer --layer-auto-zone --layer-grow-after 1.5 --seconds 5 > "$work/grow.log" 2>&1 &
grow_pid=$!
sleep 3.5
grown=$(swaymsg -t get_workspaces | python3 -I -c '
import json,sys
w=[x for x in json.load(sys.stdin) if x["focused"]][0]["rect"]
print(w["y"], w["height"])')
wait "$grow_pid"
if [ "$grown" = "56 744" ]; then
  echo "  pass  layer bar grows with its content, the exclusive zone follows (56)"
else
  echo "  FAIL  layer bar grows (usable '$grown', wanted '56 744')"; failed=$((failed + 1))
fi
# The bar slides off the screen and back (the spring of the layout): the usable
# area has the zone, then none, then the zone again.
"$BUILD/probe" --layer --layer-auto-zone --layer-hide-after 1.5 --seconds 7 > "$work/hide.log" 2>&1 &
hide_pid=$!
usable_now() {
  swaymsg -t get_workspaces | python3 -I -c '
import json,sys
w=[x for x in json.load(sys.stdin) if x["focused"]][0]["rect"]
print(w["y"], w["height"])'
}
sleep 1.0
usable_before=$(usable_now)
sleep 2.0
usable_hidden=$(usable_now)
sleep 2.5
usable_back=$(usable_now)
wait "$hide_pid"
if [ "$usable_before" = "28 772" ] && [ "$usable_hidden" = "0 800" ] && [ "$usable_back" = "28 772" ]; then
  echo "  pass  layer bar slides off and back: zone 28, 0, 28"
else
  echo "  FAIL  layer slide (usable '$usable_before', '$usable_hidden', '$usable_back')"; failed=$((failed + 1))
fi
# A second output: the surface goes where it is asked, and the compositor closes
# it when that output goes away.
swaymsg create_output > /dev/null
sleep 0.3
swaymsg output HEADLESS-2 resolution 800x600 position 1280 0 > /dev/null
expect "layer on a chosen output"     "window=800x28"                                   "$BUILD/probe" --layer --layer-output 1 --frames 30 --log-frames
"$BUILD/probe" --layer --layer-output 1 --seconds 6 > "$work/closed.log" 2>&1 &
closed_pid=$!
sleep 2.5
swaymsg output HEADLESS-2 unplug > /dev/null
wait "$closed_pid"
if grep -q "layer: closed" "$work/closed.log"; then
  echo "  pass  layer closed by the compositor (output removed): open is set to false"
else
  echo "  FAIL  layer was not closed when its output went away"; tail -3 "$work/closed.log" | sed 's/^/        /'; failed=$((failed + 1))
fi
# One surface per output, with hotplug: an output that comes gets a bar, one that
# goes loses it, and the loop goes on.
"$BUILD/probe" --layer-all --log-frames --seconds 7 > "$work/all.log" 2>&1 &
all_pid=$!
all_start=$(date +%s)
sleep 2
swaymsg create_output > /dev/null
sleep 0.3
new_output=$(swaymsg -t get_outputs | python3 -I -c '
import json,sys
print(json.load(sys.stdin)[-1]["name"])')
swaymsg output "$new_output" resolution 800x600 position 1280 0 > /dev/null
sleep 2
swaymsg output "$new_output" unplug > /dev/null
wait "$all_pid"
all_seconds=$(( $(date +%s) - all_start ))
if grep -q "window=1280x28" "$work/all.log" && grep -q "window=800x28" "$work/all.log" && [ "$all_seconds" -ge 6 ]; then
  echo "  pass  layer on every output: a bar for the output that came, the loop goes on when it goes"
else
  echo "  FAIL  layer on every output (ran ${all_seconds}s)"; grep -c "window=800x28" "$work/all.log" | sed 's/^/        800x28 frames: /'; failed=$((failed + 1))
fi
# The session lock (ext-session-lock-v1, in this sway only): while declared, the
# whole output shows the lock surface (blue); when the program stops declaring
# it the session is unlocked. A second locker is refused and does not break the first.
if command -v grim > /dev/null; then
  "$BUILD/probe" --lock 4 --seconds 7 > "$work/lock.log" 2>&1 &
  lock_pid=$!
  sleep 1.8
  grim -o HEADLESS-1 "$work/lock_during.png"
  "$BUILD/probe" --lock 1 --seconds 3 > "$work/lock2.log" 2>&1
  sleep 3.5
  grim -o HEADLESS-1 "$work/lock_after.png"
  wait "$lock_pid"
  lock_pixels=$(python3 -I -c '
import sys
from PIL import Image
a=Image.open(sys.argv[1]).convert("RGB"); b=Image.open(sys.argv[2]).convert("RGB")
print(a.getpixel((640,400)), a.getpixel((5,5)), b.getpixel((640,400)) == (0,0,255))' "$work/lock_during.png" "$work/lock_after.png" 2>/dev/null)
  if grep -q "lock: locked" "$work/lock.log" && grep -q "lock: refused" "$work/lock2.log" &&
     [ "$lock_pixels" = "(0, 0, 255) (0, 0, 255) False" ]; then
    echo "  pass  session lock: the output shows the lock surface, a second locker is refused, unlocked after"
  else
    echo "  FAIL  session lock ($lock_pixels)"; cat "$work/lock.log" "$work/lock2.log" | head -4 | sed 's/^/        /'; failed=$((failed + 1))
  fi
else
  echo "  skip  session lock (grim is not installed)"
fi
# Damage: a window that redraws only what changed (and keeps its last frame in an
# image) must show exactly the pixels of one that draws everything, at several
# moments of an animation. The panel blur is off: a frame with a blur is drawn whole.
damage_same() {  # name, scene arguments...
  name=$1; shift
  same=yes
  for at in 0.3 0.8 1.6; do
    "$BUILD/probe" --no-panel-blur --no-damage "$@" --dump "$work/dmg_off" --dump-after "$at" --seconds 3 > /dev/null 2>&1
    "$BUILD/probe" --no-panel-blur --damage "$@" --dump "$work/dmg_on" --dump-after "$at" --seconds 3 > "$work/dmg_on.log" 2>&1
    if grep -qE "Validation (Error|Warning)|VUID-" "$work/dmg_on.log"; then
      echo "  FAIL  damage, $name (validation layer)"; failed=$((failed + 1)); return
    fi
    cmp -s "$work/dmg_off" "$work/dmg_on" || same=no
  done
  if [ "$same" = yes ]; then
    echo "  pass  damage: $name is the same as a full redraw"
  else
    echo "  FAIL  damage: $name differs from a full redraw"; failed=$((failed + 1))
  fi
}
damage_same "the expanding panels" --expand-after 0.1
damage_same "a pane over the panels" --glass --pane-at 30 30 --expand-after 0.4
damage_same "text and emoji" --text
damage_same "a card" --card --expand-after 0.2
# The compositor is told what changed: small rectangles, not the whole surface.
damage_log=$(WAYLAND_DEBUG=client timeout 30 "$BUILD/probe" --no-panel-blur --damage --expand-after 0.5 --frames 400 2>&1 | grep "damage_buffer")
damage_small=$(printf '%s\n' "$damage_log" | grep -c "damage_buffer(21, 21, 286, 178)")
damage_all=$(printf '%s\n' "$damage_log" | grep -c "2147483647")
if [ "$damage_small" -gt 100 ] && [ "$damage_all" -lt 20 ]; then
  echo "  pass  damage: the compositor gets the changed rectangle ($damage_small small, $damage_all whole)"
else
  echo "  FAIL  damage: the compositor got $damage_small small and $damage_all whole rectangles"; failed=$((failed + 1))
fi
expect "backdrop blur, z order"       "blur pixels: inside=129 outside=255 corner=0"    "$BUILD/probe" --blur --verify
expect "backdrop blur, mask"          "blur pixels: inside=129 outside=255 corner=0"    "$BUILD/probe" --blur=mask --verify
expect "blur, big radius (lower level)" "blur pixels: inside=128 outside=255 corner=0"  "$BUILD/probe" --blur --blur-radius 40 --verify
expect "glass over glass, z order"    "blur stack pixel: r=191 g=64"                    "$BUILD/probe" --blur --blur-stack --verify
expect "glass over glass, mask"       "blur stack pixel: r=128 g=128"                   "$BUILD/probe" --blur=mask --blur-stack --verify
expect "kawase blur, z order"        "blur pixels: inside=137 outside=255 corner=0"    "$BUILD/probe" --blur --blur-kawase --verify
expect "kawase blur, mask"            "blur pixels: inside=137 outside=255 corner=0"    "$BUILD/probe" --blur=mask --blur-kawase --verify
expect "mask: content after the first masked node, node content" "blur mixed: red under B r-g=233" "$BUILD/probe" --blur=mask --blur-mixed --verify
expect "z order: the same scene"      "blur mixed: red under B r-g=233"                 "$BUILD/probe" --blur --blur-mixed --verify
expect "transparent window, mask: glass replaces the scene" "blur alpha: inside=128 outside=128" "$BUILD/probe" --blur=mask --blur-alpha --card --verify
expect "transparent window, z order: glass replaces the scene" "blur alpha: inside=128 outside=128" "$BUILD/probe" --blur --blur-alpha --card --verify
expect "rounded clip: the child does not poke out of a rounded pane" "rounded clip: outside corner=0 inside corner r=255 g=0 middle r=255 far=0 scroll corner=0 scroll row b=255 r=0 edge r=108" "$BUILD/probe" --rounded-clip --verify
expect "gradients: two stops, premultiplied fade, three stops" "gradient: start r=253 b=2 end b=253 r=2 middle r=127 b=128 fade r=127 b=0 top g=255 r=223 centre g=255 r=0 bottom g=29 corner=0" "$BUILD/probe" --gradient --verify
# A resize storm with blur on (floating window resized by the compositor, both
# modes): no validation message (expect checks), no crash, memory does not grow.
storm() {
  mode=$1
  "$BUILD/probe" "--blur=$mode" --blur-mixed --log-frames --rss --seconds 5 > "$work/storm.log" 2>&1 &
  storm_pid=$!
  sleep 1.5
  swaymsg '[title="^probe 1$"] floating enable' >/dev/null 2>&1
  for i in $(seq 40); do
    swaymsg "[title=\"^probe 1\$\"] resize set width $((300 + (i * 37) % 500)) px height $((250 + (i * 53) % 350)) px" >/dev/null 2>&1
    sleep 0.05
  done
  wait "$storm_pid"
  code=$?
  sizes=$(sed -n 's/.*fb=\([0-9x]*\) .*/\1/p' "$work/storm.log" | sort -u | wc -l)
  rss=$(sed -n 's/^rss: \([0-9]*\) kB/\1/p' "$work/storm.log")
  if grep -qE "Validation (Error|Warning)|VUID-|FAIL" "$work/storm.log"; then
    echo "  FAIL  resize storm with blur ($mode): validation messages"; failed=$((failed + 1))
  elif [ "$code" -ne 0 ] || [ "$sizes" -lt 3 ] || [ -z "$rss" ] || [ "$rss" -gt 600000 ]; then
    echo "  FAIL  resize storm with blur ($mode): exit=$code sizes=$sizes rss=${rss:-none} kB"; failed=$((failed + 1))
  else
    echo "  pass  resize storm with blur ($mode): $sizes sizes, exit 0, no validation message, rss $rss kB"
  fi
}
storm mask
storm z
# The same scene without blur must fail the pixel check (a check of the check).
expect "blur check catches no blur"   "caught"                                          sh -c "$BUILD/probe --blur --blur-off --verify >/dev/null 2>&1 || echo caught"

# Closing one of two windows must not stall the other: the loop time of the
# frame that destroys a window stays short (it used to wait for an idle
# device), and the validation layer stays silent. The bound is generous
# (a real stall of the device is a frame or more; a busy machine is noise).
out=$(timeout 60 "$BUILD/probe" --windows 2 --close-second 30 --frames 90 2>&1)
echo "$out" | grep -F "close:" | sed 's/^/        /'
closing=$(printf '%s\n' "$out" | sed -n 's/.*closing frame=\([0-9.]*\),.*/\1/p')
after=$(printf '%s\n' "$out" | sed -n 's/.*after max=\([0-9.]*\),.*/\1/p')
if [ -z "$closing" ]; then
  echo "  FAIL  closing a window: no timing"; failed=$((failed + 1))
elif printf '%s\n' "$out" | grep -qF "windows left=1" && awk -v c="$closing" -v a="$after" 'BEGIN { exit !(c < 100 && a < 100) }'; then
  echo "  pass  closing one of two windows does not stall the other (${closing} ms, then at most ${after} ms)"
else
  echo "  FAIL  closing a window stalls the loop (${closing} ms, then ${after} ms)"; failed=$((failed + 1))
fi
if printf '%s\n' "$out" | grep -qiE "validation|VUID"; then
  echo "  FAIL  validation messages when a window closes"
  printf '%s\n' "$out" | grep -iE "validation|VUID" | head -3 | sed 's/^/        /'
  failed=$((failed + 1))
else
  echo "  pass  no validation messages when a window closes"
fi

# The windowed test of mm-gfx (swapchain resize with the validation layer),
# if it is built.
gfx_test=../mm-gfx/build/vulkan_sdl_unified
if [ -x "$gfx_test" ]; then
  expect "mm-gfx: resize and validation" "verification passed" "$gfx_test" --frames 60 --resize --verify --validate
fi

# The demo: opens, and exits with 0 when sway closes its window.
"$BUILD/demo" > "$work/demo.log" 2>&1 &
demo_pid=$!
sleep 2.5
if swaymsg -t get_tree 2>/dev/null | grep -q '"name": "mm::ui demo"'; then
  swaymsg '[title="mm::ui demo"] kill' >/dev/null 2>&1
  wait "$demo_pid"
  if [ $? -ne 0 ]; then
    echo "  FAIL  demo exit code"; failed=$((failed + 1))
  elif grep -qF "have the same id" "$work/demo.log"; then
    echo "  FAIL  demo: two nodes with the same id"; failed=$((failed + 1))
  else
    echo "  pass  demo opens and closes, no duplicate ids"
  fi
else
  echo "  FAIL  demo window did not appear"; kill "$demo_pid" 2>/dev/null; failed=$((failed + 1))
fi

# Nothing may have reached a real session.
if command -v hyprctl >/dev/null 2>&1 && [ -n "${HYPRLAND_INSTANCE_SIGNATURE:-}" ]; then
  stray=$(WAYLAND_DISPLAY= hyprctl clients 2>/dev/null | awk '/^Window /{w=$0} /class: mm-ui/{print w}' | sort | comm -23 - "$work/known" | head -3)
  if [ -n "$stray" ]; then
    echo "  FAIL  windows reached the Hyprland session: $stray"; failed=$((failed + 1))
  else
    echo "  pass  no window reached the Hyprland session"
  fi
fi

if [ "$failed" -eq 0 ]; then
  echo "windows: all passed"
else
  echo "windows: $failed failed"
fi
[ "$failed" -eq 0 ]
