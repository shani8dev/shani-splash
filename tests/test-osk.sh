#!/bin/bash
# Self-check for shanios-osk --generate / --layout.
# Run inside an Arch environment with libxkbcommon + xkeyboard-config:
#   tests/test-osk.sh /path/to/shanios-osk
# Rendering (real plymouthd, every scene) is shani-testbed's `splash` command.
set -euo pipefail

bin=${1:-/usr/lib/shanios/shanios-osk}
[ -x "$bin" ] || { echo "SKIP: $bin not installed here" >&2; exit 0; }

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
fail() { echo "FAIL: $*"; exit 1; }

gen() {  # <layout> -> $tmp/run-<layout>
  printf 'KEYMAP=us\nXKBLAYOUT=%s\nXKBMODEL=\nXKBVARIANT=\nXKBOPTIONS=\n' "$1" >"$tmp/vc-$1"
  SHANIOS_OSK_VCONSOLE="$tmp/vc-$1" SHANIOS_OSK_RUN_DIR="$tmp/run-$1" \
    SHANIOS_OSK_SIZE=1280x800 SHANIOS_OSK_LOGO=/nonexistent "$bin" --generate >/dev/null 2>&1
}
lay() {  # <layout> -> layout TSV on stdout
  printf 'XKBLAYOUT=%s\n' "$1" >"$tmp/vl-$1"
  SHANIOS_OSK_VCONSOLE="$tmp/vl-$1" "$bin" --layout 1280 800
}

for layout in us de ru fr invalid-layout; do
  gen "$layout"
  s="$tmp/run-$layout/generated.script"
  count=$(grep -o 'key_count = [0-9]*' "$s" | grep -o '[0-9]*$')
  [ "$count" -ge 50 ] || fail "$layout produced only $count keys"
  for cb in Refresh BootProgress DisplayMessage HideMessage UpdateStatus SystemUpdate \
            DisplayPassword DisplayNormal Quit; do
    grep -q "Plymouth.Set${cb}Function" "$s" || fail "$layout script missing ${cb} callback"
  done
  for ctl in OSKS OSKB OSKM OSKP OSKC; do
    grep -q "\"$ctl\"" "$s" || fail "$layout script ignores the $ctl control"
  done
  # Every image the script loads must have been generated, and be a PNG.
  for img in $(grep -o '"[a-z_]*[0-9]*\.png"' "$s" | tr -d '"' | sort -u) \
             $(grep -o 'key_img\[[0-9]*\] = "[^"]*"' "$s" | grep -o '[a-z]*[0-9]*\.png' | sort -u); do
    [ "$img" = logo.png ] && continue          # optional: text fallback
    f="$tmp/run-$layout/$img"
    [ -s "$f" ] || fail "$layout: script loads $img but it was not generated"
    head -c 8 "$f" | od -An -tx1 | grep -q '89 50 4e 47' || fail "$layout: $img is not a PNG"
  done
  echo "PASS: $layout generated $count keys, all callbacks, controls and artwork"
done

# Layout content, from the binary's own geometry dump.
lay us | grep -qP '^char\tq\t' || fail "us has no q key"
lay us | grep -q '^altgr' && fail "us shows an AltGr key it has no symbols for"
lay us | grep -cP '^char\t<\t' | grep -qx 1 || fail "us shows the ISO <> key"
lay de | grep -qP '^char\tö\t' || fail "de has no ö"
lay de | grep -qP '^char\t@\t.*\t2$' || fail "de: @ is not on AltGr (level 2)"
lay de | grep -q '^altgr' || fail "de lost its AltGr key"
lay ru | grep -qP '^char\tй\t' || fail "ru has no й"
# fr is AZERTY: a sits where us has q.
us_q=$(lay us | awk -F'\t' '$1=="char" && $2=="q" {print $3","$4}')
fr_a=$(lay fr | awk -F'\t' '$1=="char" && $2=="a" {print $3","$4}')
[ "$us_q" = "$fr_a" ] || fail "fr: a is at $fr_a, us q at $us_q (not AZERTY)"
echo "PASS: layout content (us, de AltGr, ru, fr AZERTY)"

# Negative control: an unparseable layout falls back to a usable keyboard.
grep -q 'key_label\[[0-9]*\]\[0\] = "q"' "$tmp/run-invalid-layout/generated.script" \
  || fail "fallback layout has no q"
echo "PASS: invalid layout falls back to a usable keyboard"
