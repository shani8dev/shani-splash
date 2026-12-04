#!/usr/bin/env bash
# Pointer input at the passphrase prompt: touchpad, mouse, tablet,
# touchscreen, used together. Drives `shanios-osk --replay` (the real
# classify() and pointer_event(), no devices), so nothing here creates an
# input device - a fake touchpad on a developer's machine would move their
# desktop's cursor.
#
# Screen 1280x800, us layout: the OSK button is at (1218,46), "a" at
# (204,613) (KEY_A = 30), "s" at (287,613) (KEY_S = 31). The cursor starts
# at the centre (640,400). A touchpad with range 0..1279 x 0..799 moves the
# cursor one pixel per unit, so the expected positions are exact.
set -uo pipefail
bin=${1:?usage: test-pointer.sh ./shanios-osk}
work=$(mktemp -d); trap 'rm -rf "$work"' EXIT
pass=0; fail=0
ok()  { echo "PASS $1"; pass=$((pass + 1)); }
bad() { echo "FAIL $1"; fail=$((fail + 1)); }

run() { "$bin" --replay "$work/$1" >"$work/$1.out" 2>"$work/$1.err" || { echo "  replay exit $?: $(cat "$work/$1.err")"; }; }
has() { grep -qx -- "$2" "$work/$1.out"; }
count() { grep -cx -- "$2" "$work/$1.out"; }

TOUCHPAD="EV_ABS EV_KEY ABS_X ABS_Y BTN_TOUCH BTN_TOOL_FINGER BTN_LEFT PROP_POINTER range 0 1279 0 799"
MOUSE="EV_REL EV_KEY REL_X REL_Y BTN_LEFT"

# --- what each device is ---------------------------------------------------
cat >"$work/classify" <<EOF
size 1280 800
dev 0 $TOUCHPAD
dev 1 EV_ABS EV_KEY ABS_X ABS_Y BTN_TOUCH BTN_TOOL_FINGER BTN_LEFT
dev 2 EV_ABS EV_KEY ABS_X ABS_Y BTN_LEFT
dev 3 EV_ABS EV_KEY ABS_MT_POSITION_X ABS_MT_POSITION_Y BTN_TOUCH PROP_DIRECT
dev 4 $MOUSE
dev 5 EV_KEY
dev 6 EV_ABS EV_KEY ABS_X ABS_Y BTN_TOUCH BTN_TOOL_PEN
EOF
run classify
has classify "kind 0 3" && ok "touchpad (INPUT_PROP_POINTER) is a touchpad" || bad "touchpad (INPUT_PROP_POINTER) is a touchpad"
has classify "kind 1 3" && ok "touchpad without the property, by its finger tool" || bad "touchpad without the property, by its finger tool"
has classify "kind 2 2" && ok "QEMU usb-tablet stays a tablet" || bad "QEMU usb-tablet stays a tablet"
has classify "kind 3 1" && ok "multitouch screen is a touchscreen" || bad "multitouch screen is a touchscreen"
has classify "kind 4 4" && ok "mouse is a mouse" || bad "mouse is a mouse"
has classify "kind 5 0" && ok "a keyboard is not a pointer" || bad "a keyboard is not a pointer"
has classify "kind 6 2" && ok "a pen tablet is a tablet, not a touchpad" || bad "a pen tablet is a tablet, not a touchpad"

# --- touchpad: move, tap the OSK button, clickpad-press a key ---------------
cat >"$work/touchpad" <<EOF
size 1280 800
dev 0 $TOUCHPAD
prompt
# finger down at the pad's centre, slide to the button, lift (a move, no click)
ev 0 1000 EV_ABS ABS_X 640
ev 0 1000 EV_ABS ABS_Y 400
ev 0 1000 EV_KEY BTN_TOUCH 1
ev 0 1000 EV_SYN SYN_REPORT 0
ev 0 1100 EV_ABS ABS_X 1218
ev 0 1100 EV_ABS ABS_Y 46
ev 0 1100 EV_SYN SYN_REPORT 0
ev 0 1150 EV_KEY BTN_TOUCH 0
ev 0 1150 EV_SYN SYN_REPORT 0
# a short still tap: clicks where the cursor is (the button)
ev 0 2000 EV_ABS ABS_X 300
ev 0 2000 EV_ABS ABS_Y 300
ev 0 2000 EV_KEY BTN_TOUCH 1
ev 0 2000 EV_SYN SYN_REPORT 0
ev 0 2080 EV_KEY BTN_TOUCH 0
ev 0 2080 EV_SYN SYN_REPORT 0
# slide to "a" (-1014, +567) and press the pad down (clickpad); the
# release right after must not count as a second, tap click
ev 0 3000 EV_ABS ABS_X 1100
ev 0 3000 EV_ABS ABS_Y 100
ev 0 3000 EV_KEY BTN_TOUCH 1
ev 0 3000 EV_SYN SYN_REPORT 0
ev 0 3200 EV_ABS ABS_X 86
ev 0 3200 EV_ABS ABS_Y 667
ev 0 3200 EV_SYN SYN_REPORT 0
ev 0 3300 EV_KEY BTN_LEFT 1
ev 0 3300 EV_SYN SYN_REPORT 0
ev 0 3320 EV_KEY BTN_LEFT 0
ev 0 3330 EV_KEY BTN_TOUCH 0
ev 0 3330 EV_SYN SYN_REPORT 0
EOF
run touchpad
has touchpad "OSKB1" && ok "touchpad alone shows the OSK button" || bad "touchpad alone shows the OSK button"
first_show=$(grep -n -m1 -x OSKS1 "$work/touchpad.out" | cut -d: -f1)
on_button=$(grep -n -m1 -x OSKC0121800046 "$work/touchpad.out" | cut -d: -f1)
[[ -n $first_show && -n $on_button ]] && (( first_show > on_button )) \
  && ok "touchpad does not pop the keyboard up by itself (only the tap opens it)" \
  || bad "touchpad does not pop the keyboard up by itself (only the tap opens it)"
has touchpad "OSKC0121800046" && ok "finger travel moved the cursor onto the button" || bad "finger travel moved the cursor onto the button"
has touchpad "OSKS1" && ok "a tap on the button opened the keyboard" || bad "a tap on the button opened the keyboard"
has touchpad "OSKC0020400613" && ok "the cursor reached \"a\"" || bad "the cursor reached \"a\""
[[ $(count touchpad "TAP 30 0") == 1 ]] && ok "clickpad press typed \"a\" exactly once" || bad "clickpad press typed \"a\" exactly once ($(count touchpad 'TAP 30 0'))"

# --- taps that must NOT click, each on its own ----------------------------
# A mouse (dev 0) opens the keyboard and parks the cursor on "s", so a wrong
# touchpad click cannot hide behind a keyboard an earlier mistake closed.
setup_on_s() {
  cat <<EOF
size 1280 800
dev 0 $MOUSE
dev 1 $TOUCHPAD
prompt
ev 0 1000 EV_REL REL_X 578
ev 0 1000 EV_REL REL_Y -354
ev 0 1000 EV_SYN SYN_REPORT 0
ev 0 1050 EV_KEY BTN_LEFT 1
ev 0 1060 EV_KEY BTN_LEFT 0
ev 0 1200 EV_REL REL_X -931
ev 0 1200 EV_REL REL_Y 567
ev 0 1200 EV_SYN SYN_REPORT 0
EOF
}
{ setup_on_s; cat <<EOF
# a long rest without moving: not a tap
ev 1 4000 EV_ABS ABS_X 500
ev 1 4000 EV_ABS ABS_Y 500
ev 1 4000 EV_KEY BTN_TOUCH 1
ev 1 4000 EV_SYN SYN_REPORT 0
ev 1 4600 EV_KEY BTN_TOUCH 0
ev 1 4600 EV_SYN SYN_REPORT 0
EOF
} >"$work/rest"
{ setup_on_s; cat <<EOF
# a quick flick out and back (200 units of travel, ends where it began)
ev 1 5000 EV_ABS ABS_X 500
ev 1 5000 EV_ABS ABS_Y 500
ev 1 5000 EV_KEY BTN_TOUCH 1
ev 1 5000 EV_SYN SYN_REPORT 0
ev 1 5040 EV_ABS ABS_X 600
ev 1 5040 EV_SYN SYN_REPORT 0
ev 1 5080 EV_ABS ABS_X 500
ev 1 5080 EV_SYN SYN_REPORT 0
ev 1 5100 EV_KEY BTN_TOUCH 0
ev 1 5100 EV_SYN SYN_REPORT 0
EOF
} >"$work/flick"
{ setup_on_s; cat <<EOF
# a still, quick clickpad press: one click, not a click plus a tap
ev 1 6000 EV_ABS ABS_X 500
ev 1 6000 EV_ABS ABS_Y 500
ev 1 6000 EV_KEY BTN_TOUCH 1
ev 1 6000 EV_SYN SYN_REPORT 0
ev 1 6040 EV_KEY BTN_LEFT 1
ev 1 6040 EV_SYN SYN_REPORT 0
ev 1 6080 EV_KEY BTN_LEFT 0
ev 1 6100 EV_KEY BTN_TOUCH 0
ev 1 6100 EV_SYN SYN_REPORT 0
EOF
} >"$work/press"
{ setup_on_s; cat <<EOF
# control: the same short still touch without a press IS a tap
ev 1 7000 EV_ABS ABS_X 500
ev 1 7000 EV_ABS ABS_Y 500
ev 1 7000 EV_KEY BTN_TOUCH 1
ev 1 7000 EV_SYN SYN_REPORT 0
ev 1 7080 EV_KEY BTN_TOUCH 0
ev 1 7080 EV_SYN SYN_REPORT 0
EOF
} >"$work/tap"
for f in rest flick press tap; do run $f; done
has tap "OSKS1" && [[ $(count tap "TAP 31 0") == 1 ]] && ok "(control) a short still touch types \"s\"" || bad "(control) a short still touch types \"s\""
has rest "OSKS1" && ! has rest "TAP 31 0" && ok "a long rest on the pad types nothing" || bad "a long rest on the pad types nothing"
has flick "OSKS1" && ! has flick "TAP 31 0" && ok "a quick flick types nothing" || bad "a quick flick types nothing"
[[ $(count press "TAP 31 0") == 1 ]] && ok "a clickpad press types once, not press + tap" || bad "a clickpad press types once, not press + tap ($(count press 'TAP 31 0'))"

# --- mouse and touchpad share one cursor ------------------------------------
cat >"$work/both" <<EOF
size 1280 800
dev 0 $MOUSE
dev 1 $TOUCHPAD
prompt
ev 0 1000 EV_REL REL_X 578
ev 0 1000 EV_REL REL_Y -354
ev 0 1000 EV_SYN SYN_REPORT 0
ev 0 1100 EV_KEY BTN_LEFT 1
ev 0 1150 EV_KEY BTN_LEFT 0
# the touchpad carries on from the mouse's cursor: (1218,46) -> "a"
ev 1 2000 EV_ABS ABS_X 1100
ev 1 2000 EV_ABS ABS_Y 100
ev 1 2000 EV_KEY BTN_TOUCH 1
ev 1 2000 EV_SYN SYN_REPORT 0
ev 1 2100 EV_ABS ABS_X 86
ev 1 2100 EV_ABS ABS_Y 667
ev 1 2100 EV_SYN SYN_REPORT 0
ev 1 2150 EV_KEY BTN_TOUCH 0
ev 1 2150 EV_SYN SYN_REPORT 0
ev 1 3000 EV_KEY BTN_TOUCH 1
ev 1 3000 EV_SYN SYN_REPORT 0
ev 1 3080 EV_KEY BTN_TOUCH 0
ev 1 3080 EV_SYN SYN_REPORT 0
EOF
run both
has both "OSKS1" && ok "mouse click on the button opened the keyboard" || bad "mouse click on the button opened the keyboard"
has both "TAP 30 0" && ok "the touchpad continued from the mouse's cursor and typed \"a\"" || bad "the touchpad continued from the mouse's cursor and typed \"a\""

# --- a touchscreen next to a touchpad still auto-shows and taps in place ----
cat >"$work/screen" <<EOF
size 1280 800
dev 0 $TOUCHPAD
dev 1 EV_ABS EV_KEY ABS_MT_POSITION_X ABS_MT_POSITION_Y BTN_TOUCH PROP_DIRECT range 0 1279 0 799
prompt
ev 1 1000 EV_ABS ABS_MT_POSITION_X 287
ev 1 1000 EV_ABS ABS_MT_POSITION_Y 613
ev 1 1000 EV_KEY BTN_TOUCH 1
ev 1 1000 EV_SYN SYN_REPORT 0
ev 1 1050 EV_KEY BTN_TOUCH 0
ev 1 1050 EV_SYN SYN_REPORT 0
EOF
run screen
has screen "OSKS1" && ok "a touchscreen still opens the keyboard by itself" || bad "a touchscreen still opens the keyboard by itself"
has screen "TAP 31 0" && ok "a touchscreen tap types where it lands (\"s\")" || bad "a touchscreen tap types where it lands (\"s\")"
! grep -q '^OSKC' "$work/screen.out" || [[ $(grep -c '^OSKC' "$work/screen.out") -le 1 ]] \
  && ok "a touchscreen tap does not drag the cursor" || bad "a touchscreen tap does not drag the cursor"

echo "$pass passed, $fail failed"
(( fail == 0 ))
