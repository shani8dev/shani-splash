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

    # Theme (shipped by shani-settings, the same files the real root uses for
    # the shutdown splash). Script and artwork are generated at boot for the
    # real screen and XKB layout; the logo is copied in by the generator.
    inst_simple /usr/share/plymouth/themes/shani-osk/shani-osk.plymouth
    inst_simple /usr/share/plymouth/themes/shani-osk/logo.png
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

    # The helper writes a virtual keyboard through /dev/uinput.
    instmods uinput
}

installkernel() {
    return 0
}
