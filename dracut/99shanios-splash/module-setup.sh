#!/bin/bash
# dracut module: ShaniOS boot splash with touchscreen OSK.
# Keeps Plymouth; installs a generated script theme plus the uinput helper.
# No Plymouth C patch, no sway/seatd/Quickshell in the initramfs.

check() {
    require_binaries plymouth plymouthd /usr/lib/shanios/shanios-osk || return 1
    [ -f /usr/share/plymouth/themes/shani-osk/shani-osk.plymouth ] || return 1
    return 0
}

depends() {
    echo plymouth systemd
    return 0
}

install() {
    # Helper, built by shani-settings (gcc + libxkbcommon in its makedepends).
    inst_simple /usr/lib/shanios/shanios-osk /usr/lib/shanios/shanios-osk
    inst_libdir_file 'libxkbcommon.so*'

    # Theme (the same file the real root uses for the shutdown splash). Script
    # and artwork are generated at boot for the real screen and XKB layout; the
    # logo is the UKI firmware splash (shani-branding), decoded by the generator.
    inst_simple /usr/share/plymouth/themes/shani-osk/shani-osk.plymouth
    [ -f /usr/share/systemd/bootctl/splash-shani.bmp ] && inst_simple /usr/share/systemd/bootctl/splash-shani.bmp

    # Text: the initramfs has Plymouth's freetype label plugin, which draws
    # every label in /usr/share/fonts/Plymouth.ttf (pango is not installed).
    # Use shani-shell's Inter when the image has it, else the system sans;
    # without this only a monospace font may be linked and labels vanish.
    local font
    font=$(fc-match -f '%{file}' 'Inter:style=Regular' 2>/dev/null)
    case "$font" in *[Ii]nter*) ;; *) font=$(fc-match -f '%{file}' 'sans-serif:style=Regular' 2>/dev/null) ;; esac
    if [ -f "$font" ]; then
        inst_simple "$font"
        mkdir -p "$initdir/usr/share/fonts"
        ln -sf "$font" "$initdir/usr/share/fonts/Plymouth.ttf"
    fi
    inst_libdir_file "plymouth/script.so"
    inst_simple "$moddir/plymouthd.conf" /etc/plymouth/plymouthd.conf

    # Unit ordering: generate the script before plymouthd loads the theme.
    inst_simple "$moddir/shanios-osk-generate.service" \
        "$systemdsystemunitdir/shanios-osk-generate.service"
    inst_simple "$moddir/plymouth-start.service.d/10-shani-osk.conf" \
        "$systemdsystemunitdir/plymouth-start.service.d/10-shani-osk.conf"
    inst_simple "$moddir/plymouth-start.service.d/11-shani-graphical.conf" \
        "$systemdsystemunitdir/plymouth-start.service.d/11-shani-graphical.conf"

    mkdir -p "$initdir$systemdsystemunitdir/initrd.target.wants"
    ln -sf "$systemdsystemunitdir/shanios-osk-generate.service" \
        "$initdir$systemdsystemunitdir/initrd.target.wants/shanios-osk-generate.service"

}

installkernel() {
    # The helper writes a virtual keyboard through /dev/uinput and reads the
    # touchscreen: USB/I2C HID multitouch, Wacom/Elan/Goodix/Silead panels.
    instmods uinput hid_multitouch hid_generic usbhid i2c_hid_acpi i2c_hid_of wacom
    hostonly='' instmods -s "=drivers/input/touchscreen"
    return 0
}
