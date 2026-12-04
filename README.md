# shani-splash

The Shani OS boot splash: one Plymouth theme from the first frame of the
initramfs, through the LUKS passphrase prompt, to shutdown and reboot, drawn
in shani-shell's design language (dark tokens, `#ff7f50` accent, the
greeter's glass card, `ScreenKeyboard.qml` keys).

## Screenshots

From a real encrypted install, booted in a virtual machine: the passphrase
prompt, the on-screen keyboard opened from the button at the top right, and
the passphrase typed on it by the test robot through a touch device.

<table>
<tr>
<td align="center" width="33%"><img src="docs/screenshots/boot-prompt.webp" alt="The disk passphrase prompt at boot"><br><b>Passphrase prompt</b></td>
<td align="center" width="33%"><img src="docs/screenshots/boot-keyboard.webp" alt="The on-screen keyboard docked below the prompt"><br><b>On-screen keyboard</b></td>
<td align="center" width="33%"><img src="docs/screenshots/boot-typed.webp" alt="The passphrase being typed on the on-screen keyboard"><br><b>Typing on it</b></td>
</tr>
</table>

The rest of the splash, rendered by the theme in real plymouthd
(`build.sh test splash`):

<table>
<tr>
<td align="center" width="33%"><img src="docs/screenshots/render-boot.webp" alt="The boot splash: the logo and a spinner"><br><b>Boot</b> — the firmware logo, unmoved</td>
<td align="center" width="33%"><img src="docs/screenshots/render-osk-shift.webp" alt="The keyboard with Shift on"><br><b>Shift</b> — one-shot, keys relabelled</td>
<td align="center" width="33%"><img src="docs/screenshots/render-updates.webp" alt="Installing updates with a progress bar"><br><b>Updates</b></td>
</tr>
<tr>
<td align="center"><img src="docs/screenshots/render-shutdown.webp" alt="Shutting down"><br><b>Shutting down</b></td>
<td align="center"><img src="docs/screenshots/render-reboot.webp" alt="Restarting"><br><b>Restarting</b></td>
<td></td>
</tr>
</table>

## What is in it

- **`src/shanios-osk.c`**: one small C helper.
  - `--generate` writes the Plymouth script theme and all its artwork (PNGs
    rasterised for the real screen size) into `/run/shanios-osk`.
  - `--serve` types into the passphrase prompt through `/dev/uinput` from
    every pointing device at once, including ones plugged in at the prompt:
    a touchscreen taps where it lands, a mouse or touchpad moves one shared
    cursor (a touchpad by finger travel; a press or a short still tap
    clicks), and a tablet clicks where it points. It only emits key codes
    and never sees the passphrase.
  - `--layout W H` prints the key geometry, which the test robots use.
  - `--replay FILE` runs the pointer logic on scripted device capabilities and
    events, with no devices, and prints what it would send
    (`tests/test-pointer.sh`).
- **On-screen keyboard**: the physical layout from the number row to the space
  bar, with every key resolved through libxkbcommon from `/etc/vconsole.conf`'s
  XKB fields, the same ones Plymouth uses.
  - Shift and AltGr levels work, and so do dead keys and the ISO `<>` key.
  - Shift and AltGr are one-shot, like a phone keyboard, and Caps toggles.
  - The keyboard shows itself on touchscreens. A keyboard button brings it up
    with a mouse, touchpad or tablet.
- **`dracut/99shanios-splash`**: puts the helper, the theme and the units into
  the initramfs.
- **`systemd/shanios-osk-theme.service`**: regenerates the theme on the real
  root when the initramfs did not, so shutdown always has a theme.
- **The logo** is the UKI firmware splash itself,
  `/usr/share/systemd/bootctl/splash-shani.bmp` from the `shani-branding`
  package (`shani-pkgbuilds/shani-branding`). `--generate` decodes the BMP, and
  the theme draws it unscaled at the screen centre where systemd-stub draws it,
  so the hand-off is seamless and there is no second copy to keep in step.
  `SHANIOS_OSK_LOGO` names another file (`.bmp` or `.png`).

## Build and test

```sh
make && make check               # generator + layout tests (needs libxkbcommon, xkeyboard-config)
```

Rendering is checked with the real plymouthd, scene by scene (boot, prompt,
typing, keyboard, shift, key press, updates, shutdown), by shani-testbed:

```sh
cd ../shani-install-media
./run_in_container.sh build.sh test splash [--layout=de] [--size=1920x1080]
```

Packaged as `shani-splash` in shani-pkgbuilds and installed in every desktop
image. The server profile keeps Plymouth masked.
