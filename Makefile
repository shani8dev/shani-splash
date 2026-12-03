# shani-splash: initramfs boot splash + LUKS on-screen keyboard for ShaniOS.
CC      ?= gcc
CFLAGS  ?= -O2 -Wall -Wextra
PREFIX  ?= /usr
DESTDIR ?=
XKB_CFLAGS := $(shell pkg-config --cflags xkbcommon)
XKB_LIBS   := $(shell pkg-config --libs xkbcommon)

all: shanios-osk

shanios-osk: src/shanios-osk.c
	$(CC) $(CFLAGS) $(CPPFLAGS) $(XKB_CFLAGS) -o $@ $< $(LDFLAGS) $(XKB_LIBS) -lm

check: shanios-osk
	tests/test-osk.sh ./shanios-osk

install: shanios-osk
	install -Dm755 shanios-osk $(DESTDIR)$(PREFIX)/lib/shanios/shanios-osk
	install -Dm644 theme/shani-osk.plymouth $(DESTDIR)$(PREFIX)/share/plymouth/themes/shani-osk/shani-osk.plymouth
	install -Dm644 theme/logo.png $(DESTDIR)$(PREFIX)/share/plymouth/themes/shani-osk/logo.png
	install -Dm644 systemd/shanios-osk-theme.service $(DESTDIR)$(PREFIX)/lib/systemd/system/shanios-osk-theme.service
	install -Dm644 systemd/shanios-osk-serve.path $(DESTDIR)$(PREFIX)/lib/systemd/system/shanios-osk-serve.path
	install -Dm644 systemd/shanios-osk-serve.service $(DESTDIR)$(PREFIX)/lib/systemd/system/shanios-osk-serve.service
	install -Dm644 systemd/plymouth-quit.service.d/10-shani-retain-splash.conf $(DESTDIR)$(PREFIX)/lib/systemd/system/plymouth-quit.service.d/10-shani-retain-splash.conf
	cd dracut && find 99shanios-splash -type f -exec install -Dm644 {} $(DESTDIR)$(PREFIX)/lib/dracut/modules.d/{} \;
	chmod 755 $(DESTDIR)$(PREFIX)/lib/dracut/modules.d/99shanios-splash/module-setup.sh
	install -Dm644 mkinitcpio/install/shani-splash $(DESTDIR)$(PREFIX)/lib/initcpio/install/shani-splash
	install -Dm644 mkinitcpio/hooks/shani-splash $(DESTDIR)$(PREFIX)/lib/initcpio/hooks/shani-splash

clean:
	rm -f shanios-osk

.PHONY: all check install clean
