#!/bin/sh
# Runs a command in a headless sway of its own, on its own socket (never the
# session of the user), under a lock so two runs do not overlap.
#   tools/headless_sway.sh [-s SCALE] command args...
# WAYLAND_DISPLAY, SDL_VIDEODRIVER and SWAYSOCK are set for the command.
set -u
scale=1
if [ "${1:-}" = "-s" ]; then scale=$2; shift 2; fi
runtime=${XDG_RUNTIME_DIR:?XDG_RUNTIME_DIR is not set}
work=$(mktemp -d)
printf '%s\n' "output HEADLESS-1 resolution 1280x800 position 0 0 scale $scale" > "$work/sway.conf"
lock=${XDG_RUNTIME_DIR}/mm-ui-sway.lock
exec 9>"$lock"
flock 9
before=$(ls "$runtime" | grep -E '^wayland-[0-9]+$' | sort)
env -u HYPRLAND_INSTANCE_SIGNATURE -u WAYLAND_DISPLAY -u SWAYSOCK WLR_BACKENDS=headless WLR_LIBINPUT_NO_DEVICES=1 \
  sway -c "$work/sway.conf" > "$work/log" 2>&1 &
pid=$!
display=
for _ in $(seq 50); do
  sleep 0.1
  now=$(ls "$runtime" | grep -E '^wayland-[0-9]+$' | sort)
  display=$(printf '%s\n%s\n' "$before" "$now" | sort | uniq -u | head -1)
  [ -n "$display" ] && break
done
[ -n "$display" ] || { echo "sway did not start"; cat "$work/log"; kill "$pid" 2>/dev/null; exit 2; }
export WAYLAND_DISPLAY=$display SDL_VIDEODRIVER=wayland
sock=$(ls "$runtime" | grep -E "^sway-ipc\..*\.$pid\.sock$" | head -1)
[ -n "$sock" ] && export SWAYSOCK=$runtime/$sock
"$@"
code=$?
kill "$pid" 2>/dev/null
sleep 0.5
kill -9 "$pid" 2>/dev/null
rm -rf "$work"
exit $code
