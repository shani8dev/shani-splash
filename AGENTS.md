# Agent instructions: shani-splash

The boot splash, the LUKS on-screen keyboard and the shutdown splash for
Shani OS. Read `README.md` first.

## Verify by running it, not by reading it

- `make check` runs the generator and layout tests. It is not enough for a
  visual or callback change.
- `../shani-install-media/run_in_container.sh build.sh test splash` renders
  the real theme in real plymouthd (x11 renderer under Xvfb) and drives every
  scene. It fails on script errors, blank frames, and scenes that do not change
  the screen. Look at the PNGs in `test-env/disk/splash/` as well.
- The initramfs and real-input path is proven only by a real boot:
  `test iso-install ... --encrypted --boot-only --osk-robot`. The robot clicks
  the passphrase on the OSK through a QEMU usb-tablet. It uses
  `shani-testbed/boot-probes/osk-us-keymap.tsv`, which is
  `shanios-osk --layout 1280 800`. Regenerate it whenever the geometry changes.
- Pointer input is `classify()` + `pointer_event()` in the helper, and
  `tests/test-pointer.sh` drives both through `--replay` (fake touchpad,
  mouse, tablet and touchscreen; no real device - a fake touchpad on a
  developer's machine moves their desktop's cursor). Each of its negative
  checks was seen to fail against a mutated helper (touchpads rejected, no
  tap slop, no tap time limit, press counted twice). Before this, a modern
  touchpad (absolute, `INPUT_PROP_POINTER`) was rejected outright and only
  one pointer was ever opened. Real touchpad hardware is still unproven;
  QEMU has no touchpad device.

## Rules

- Never log, store or print the passphrase. The helper only emits key codes.
- The theme script has no file I/O and no pointer events. The helper talks to
  it only through `plymouth display-message` control strings:
  - `OSKS0/1`: show or hide the keyboard
  - `OSKB0/1`: a pointer exists
  - `OSKMscA`: Shift, Caps and AltGr state
  - `OSKPnnn`: key press flash
  - `OSKCxxxxxyyyyy`: cursor position

  Keep `control()` in the script and the senders in C in step.
- Colours and radii mirror `shani-shell/shani/Common/Theme.qml`,
  `greeter/shell.qml` and `Common/ScreenKeyboard.qml`. Change them together.
  The card and field sizes are the greeter's (380 wide, 42-high field).
- The background is flat black and the boot logo is `splash-shani.bmp`
  (shani-branding, decoded by `--generate`; there is no second copy),
  unscaled at the screen centre, because that is what systemd-stub draws first.
  The harness check `splash-firmware-handoff` fails if either drifts. Mode
  titles stack under the logo; never place them at a fixed screen fraction.
- A layout change must keep every physical key in its place. Dropping a key
  re-centres its row and moves every key after it, which once broke AZERTY.
  `tests/test-osk.sh` checks that fr `a` sits where us `q` does.
