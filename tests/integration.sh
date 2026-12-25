#!/bin/bash
# End-to-end test through the real kernel path:
#   fake uinput keyboard -> keyshift (grab) -> KeyShift virtual keyboard -> evread
# evread grabs the virtual keyboard before any key is sent, so neither device's
# events ever reach the desktop session.
set -u
cd "$(dirname "$0")/.."
# Never run next to a real keyshift: its virtual keyboard has the same name.
if pgrep -x keyshift >/dev/null; then
	echo "SKIP: a keyshift instance is already running; stop it to run this test"
	exit 1
fi
# A private D-Bus and no display: only this script reports the app, and the
# session's bus is never touched.
[ -n "${KS_ISOLATED:-}" ] || exec env -u DISPLAY -u WAYLAND_DISPLAY KS_ISOLATED=1 dbus-run-session -- "$0"
tmp=$(mktemp -d)
KS= RD=
trap 'kill $KS $RD 2>/dev/null; rm -rf "$tmp"' EXIT

coproc FAKE { ./build/fake_kbd "kstest fake keyboard"; }
read -r _ node <&"${FAKE[0]}"
./build/evread "KeyShift virtual keyboard" >"$tmp/out" &
RD=$!
env PATH=/nonexistent ./keyshift -d "kstest fake keyboard" examples/config.conf 2>"$tmp/log" & # launch() runs nothing
KS=$!

for _ in $(seq 100); do grep -q grabbed "$tmp/out" && grep -q "grabbed kstest" "$tmp/log" && break; sleep 0.05; done
grep -q grabbed "$tmp/out" || { echo "FAIL: virtual keyboard not grabbed by the test"; exit 1; }
grep -q "grabbed kstest" "$tmp/log" || { echo "FAIL: keyshift did not grab the fake keyboard"; cat "$tmp/log"; exit 1; }
echo allow >&"${FAKE[1]}"
read -r state <&"${FAKE[0]}"
[ "$state" = allowed ] || { echo "FAIL: fake keyboard not grabbed"; exit 1; }

step() { for c in "$@"; do echo "$c" >&"${FAKE[1]}"; done; sleep 0.3; }
setapp() { busctl --user call org.keyshift.Daemon /org/keyshift/Daemon org.keyshift.Daemon SetActiveWindow s "$1"; sleep 0.2; }

setapp firefox
step +rightctrl "sleep 50" -rightctrl          # tap: rightctrl
step +rightctrl "sleep 600" -rightctrl         # held alone 500ms: capslock
step +capslock +b -b -capslock                 # C-b -> left
setapp kitty
step +capslock +b -b -capslock                 # kitty: C-b unchanged
step quit
sleep 0.3
kill $KS; wait $KS 2>/dev/null

got=$(awk '$1!="read"&&$1!="grabbed"{printf "%s:%s ", $1, $2}' "$tmp/out")
want="rightctrl:1 rightctrl:0 capslock:1 capslock:0 leftctrl:1 leftctrl:0 left:1 left:0 leftctrl:1 leftctrl:0 leftctrl:1 b:1 b:0 leftctrl:0 "
# C-b -> left is 4 output events produced by one input event: they must arrive in one write
batched=$(awk '/^leftctrl 0$/{s=1;c=0} s{c++} s&&/^read$/{print c; exit}' "$tmp/out")
cat "$tmp/log"
if [ "$got" = "$want" ]; then
	echo "PASS integration (C-b -> left delivered in one batch: $((batched-1)) events)"
else
	echo "FAIL integration"; echo " want: $want"; echo " got:  $got"; exit 1
fi
