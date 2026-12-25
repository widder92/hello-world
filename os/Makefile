# HelloOS (x86-64, UEFI) - Build
#
#   make          baut build/BOOTX64.EFI und das Disk-Image build/helloos.img
#   make run      startet HelloOS in QEMU (Fenster)
#   make run-usb  wie run, aber mit USB-Tastatur und -Maus statt PS/2
#   make test     bootet ohne Bildschirm und prüft die wichtigsten Befehle
#   make check    prüft Kryptografie (gegen eine Referenzbibliothek) und Browser-Unterbau
#   make update-key      erzeugt das Schlüsselpaar für signierte Updates
#   make update-package  baut build/update/helloos.upd und helloos.version
#   make clean    räumt auf

BUILD   := build
EFI     := $(BUILD)/BOOTX64.EFI
IMAGE   := $(BUILD)/helloos.img

CC      := clang
LD      := lld-link
AS      := nasm
PYTHON  := python3
QEMU    := qemu-system-x86_64

# UEFI-Firmware für QEMU (Paket "ovmf"); bei Bedarf überschreiben:
#   make run OVMF=/pfad/zu/OVMF.fd
OVMF    := $(firstword $(wildcard /usr/share/ovmf/OVMF.fd \
               /usr/share/OVMF/OVMF.fd /usr/share/edk2/ovmf/OVMF.fd \
               /usr/share/edk2/x64/OVMF.4m.fd /usr/share/qemu/OVMF.fd \
               /opt/homebrew/share/qemu/edk2-x86_64-code.fd \
               /usr/local/share/qemu/edk2-x86_64-code.fd))

# --- Updates ---------------------------------------------------------------
# Build-Nummer: Anzahl der Commits - wächst mit jeder Änderung von selbst.
OS_BUILD   := $(shell git rev-list --count HEAD 2>/dev/null || echo 0)
# Hier sucht HelloOS nach helloos.version und helloos.upd.
UPDATE_URL := https://raw.githubusercontent.com/widder92/hello-world/helloos-updates
# Öffentlicher Schlüssel; ohne ihn sind Updates abgeschaltet.
UPDATE_KEY := $(shell cat update-key.pub 2>/dev/null)
# "Was ist neu": wird vor der Installation eines Updates angezeigt.
NOTES      := NEUES.txt

# --- HTTPS -----------------------------------------------------------------
# Adresse der Claude-API; nur für Tests gegen einen Nachbau interessant.
CLAUDE_API_URL := https://api.anthropic.com

# Zusätzliche Zertifizierungsstellen (PEM-Datei), denen HelloOS neben den
# eingebauten vertrauen soll - etwa für einen eigenen Server oder einen
# Firmen-Proxy, der HTTPS-Verbindungen aufbricht. Normalerweise leer.
EXTRA_CA   :=

# UEFI-Programme sind PE-Dateien wie unter Windows - daher dieses Ziel.
CFLAGS  := --target=x86_64-unknown-windows -std=gnu11 -O2 -Wall -Wextra \
           -ffreestanding -fno-stack-protector -fshort-wchar -mno-red-zone \
           -mgeneral-regs-only -mno-stack-arg-probe -MMD -MP -I$(BUILD)
LDFLAGS := /subsystem:efi_application /entry:efi_main /nodefaultlib

# Die JavaScript-Maschine rechnet mit Kommazahlen. Nur ihre Dateien (js_*.c
# und die Anbindung dom_js.c) dürfen dafür die SSE-Register benutzen; der
# Taskwechsel sichert sie. Der übrige Kernel bleibt bei ganzen Zahlen, damit
# Interrupts diese Register nie anfassen.
JS_CFLAGS := $(filter-out -mgeneral-regs-only,$(CFLAGS)) -msse2 -fno-math-errno

C_SRCS   := $(wildcard kernel/*.c)
ASM_SRCS := $(wildcard kernel/*.asm)
OBJS     := $(patsubst kernel/%.c,$(BUILD)/%.obj,$(C_SRCS)) \
            $(patsubst kernel/%.asm,$(BUILD)/%.asm.obj,$(ASM_SRCS))

# QEMU: Das Image steckt als USB-Stick an einem xHCI-Controller (so kann
# HelloOS es selbst ansprechen und aktualisieren), dazu eine Netzwerkkarte.
QEMU_FLAGS := -machine q35 -m 512 -bios $(OVMF) -device qemu-xhci \
              -drive if=none,id=stick,format=raw,file=$(IMAGE) \
              -device usb-storage,drive=stick \
              -netdev user,id=net0 -device e1000e,netdev=net0

.PHONY: all run run-usb test check clean update-key update-package FORCE

all: $(IMAGE)

$(BUILD):
	mkdir -p $@

# Einstellungen für den Updater; die Datei ändert sich nur, wenn sich ein
# Wert ändert - sonst würde jedes "make" neu übersetzen.
$(BUILD)/update-config.h: FORCE | $(BUILD)
	@$(PYTHON) tools/update-tool.py config $@ '$(OS_BUILD)' '$(UPDATE_URL)' \
	    '$(UPDATE_KEY)' $(NOTES)

$(BUILD)/update.obj: $(BUILD)/update-config.h
$(BUILD)/claude.obj: CFLAGS += -DCLAUDE_API_URL='"$(CLAUDE_API_URL)"'

$(BUILD)/%.obj: kernel/%.c | $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/js_%.obj: kernel/js_%.c | $(BUILD)
	$(CC) $(JS_CFLAGS) -c $< -o $@

# Der in JavaScript geschriebene Teil der JavaScript-Maschine und der des
# Browsers werden fest eingebaut.
$(BUILD)/jslib.inc: kernel/jslib.js tools/embed.py | $(BUILD)
	$(PYTHON) tools/embed.py $< jslib_js $@

$(BUILD)/js_lib2.obj: kernel/js_lib2.c $(BUILD)/jslib.inc | $(BUILD)
	$(CC) $(JS_CFLAGS) -c $< -o $@

$(BUILD)/domlib.inc: kernel/domlib.js tools/embed.py | $(BUILD)
	$(PYTHON) tools/embed.py $< domlib_js $@

$(BUILD)/dom_js.obj: kernel/dom_js.c $(BUILD)/domlib.inc | $(BUILD)
	$(CC) $(JS_CFLAGS) -c $< -o $@

$(BUILD)/%.asm.obj: kernel/%.asm | $(BUILD)
	$(AS) -f win64 -i$(BUILD)/ $< -o $@

$(BUILD)/extra-ca.bin: FORCE | $(BUILD)
	@$(PYTHON) tools/mkroots.py $@ $(EXTRA_CA)

$(BUILD)/tls_roots.asm.obj: kernel/tls_roots.bin $(BUILD)/extra-ca.bin
$(BUILD)/fonts.asm.obj: fonts/DejaVuSans.ttf fonts/DejaVuSans-Bold.ttf

$(EFI): $(OBJS)
	$(LD) $(LDFLAGS) /out:$@ $(OBJS)

# Disk-Image mit GPT und EFI-Systempartition (FAT32), darin \EFI\BOOT\BOOTX64.EFI
$(IMAGE): $(EFI) tools/mkimage.py
	$(PYTHON) tools/mkimage.py $(EFI) $@

run: $(IMAGE)
	$(QEMU) $(QEMU_FLAGS) -serial stdio

run-usb: $(IMAGE)
	$(QEMU) $(QEMU_FLAGS) -serial stdio -device usb-kbd -device usb-mouse

update-key:
	$(PYTHON) tools/update-tool.py keygen

update-package: $(EFI)
	$(PYTHON) tools/update-tool.py pack $(EFI) $(OS_BUILD) $(BUILD)/update $(NOTES)

test: $(IMAGE)
	QEMU="$(QEMU)" OVMF="$(OVMF)" ./tools/smoke-test.sh $(IMAGE)

# Läuft auf dem Entwicklungsrechner; braucht die Python-Pakete "cryptography" und "Pillow".
# Die JavaScript-Maschine: läuft auch auf dem Entwicklungsrechner
JS_ENGINE := $(wildcard kernel/js_*.c)

check: | $(BUILD)
	$(PYTHON) tests/crypto_test.py
	cc -O1 -g -fsanitize=address,undefined -Wall -Wno-builtin-declaration-mismatch \
	    -Wno-format-truncation \
	    -o $(BUILD)/web_test tests/web_test.c kernel/html.c kernel/url.c kernel/css.c
	$(BUILD)/web_test
	cc -O1 -g -fsanitize=address,undefined -Wall -Wextra -Wno-builtin-declaration-mismatch \
	    -o $(BUILD)/http_test tests/http_test.c kernel/http.c
	$(BUILD)/http_test
	cc -O1 -g -fsanitize=address,undefined -Wall -o $(BUILD)/block_test tests/block_test.c
	$(BUILD)/block_test
	cc -O1 -g -fsanitize=address,undefined -Wall -Wextra -o $(BUILD)/heap_test \
	    tests/heap_test.c kernel/heap.c
	$(BUILD)/heap_test
	cc -O1 -g -fsanitize=address,undefined -Wall -Wextra -Wno-builtin-declaration-mismatch \
	    -include tests/host_cpu.h -o $(BUILD)/fs_test tests/fs_test.c kernel/storage.c \
	    kernel/fat.c kernel/string.c
	$(BUILD)/fs_test
	cc -O1 -g -fsanitize=address,undefined -Wall -Wextra -Wno-builtin-declaration-mismatch \
	    -include tests/host_cpu.h -o $(BUILD)/settings_test tests/settings_test.c kernel/time.c \
	    kernel/background.c kernel/string.c kernel/image.c kernel/image_png.c \
	    kernel/image_jpeg.c kernel/image_gif.c kernel/inflate.c
	$(BUILD)/settings_test
	cc -O1 -g -fsanitize=address,undefined -Wall -Wextra -Wno-builtin-declaration-mismatch \
	    -include tests/host_cpu.h -o $(BUILD)/textedit_test tests/textedit_test.c \
	    kernel/highlight.c kernel/clipboard.c kernel/string.c
	$(BUILD)/textedit_test
	cc -O1 -g -fsanitize=address,undefined -Wall -Wextra -Wno-builtin-declaration-mismatch \
	    -include tests/host_cpu.h -o $(BUILD)/highlight_test tests/highlight_test.c \
	    kernel/string.c
	$(BUILD)/highlight_test
	cc -O1 -g -fsanitize=address,undefined -Wall -Wextra -Wno-builtin-declaration-mismatch \
	    -Wno-format -include tests/host_cpu.h -o $(BUILD)/tree_test tests/tree_test.c \
	    kernel/sftp_tree.c kernel/sftp.c kernel/fs.c
	$(BUILD)/tree_test
	cc -O1 -g -fsanitize=address,undefined -Wall -Wextra -Wno-builtin-declaration-mismatch \
	    -Wno-format -include tests/host_cpu.h -o $(BUILD)/sshkey_test tests/sshkey_test.c \
	    kernel/sshkey.c kernel/crypto_hash.c kernel/crypto_aes.c kernel/crypto_bcrypt.c \
	    kernel/crypto_argon2.c kernel/crypto_curve.c kernel/crypto_pk.c kernel/string.c
	$(PYTHON) tests/sshkey_test.py $(BUILD)/sshkey_test
	cc -O1 -g -fsanitize=address,undefined -Wall -Wextra -o $(BUILD)/hid_test \
	    tests/hid_test.c kernel/hid.c
	$(BUILD)/hid_test
	cc -O1 -g -fsanitize=address,undefined -Wall -Wextra -o $(BUILD)/image_test \
	    tests/image_test.c kernel/image.c kernel/image_png.c kernel/image_jpeg.c \
	    kernel/image_gif.c kernel/inflate.c
	$(PYTHON) tests/image_test.py $(BUILD)/image_test
	cc -O1 -g -fsanitize=address,undefined -Wall -Wextra -o $(BUILD)/font_test \
	    tests/font_test.c kernel/truetype.c
	$(PYTHON) tests/font_test.py $(BUILD)/font_test fonts/DejaVuSans.ttf fonts/DejaVuSans-Bold.ttf
	cc -O1 -g -fsanitize=address,undefined -Wall -Wextra -o $(BUILD)/css_test \
	    tests/css_test.c kernel/css.c
	$(BUILD)/css_test
	$(PYTHON) tools/embed.py kernel/jslib.js jslib_js $(BUILD)/jslib.inc
	cc -O1 -g -fsanitize=address,undefined -fno-math-errno -Wall -Wextra -I$(BUILD) \
	    -o $(BUILD)/js_test tests/js_test.c $(JS_ENGINE)
	$(BUILD)/js_test
	$(BUILD)/js_test --fuzz 4000
	@if command -v node >/dev/null 2>&1; then \
	    TZ=UTC LANG=de_DE.UTF-8 LC_ALL=de_DE.UTF-8 node tests/js_oracle.js; \
	else echo "(Node.js fehlt: die Erwartungen der Skript-Tests bleiben ungeprüft)"; fi
	cc -O1 -g -fsanitize=address,undefined -Wall -Wextra -o $(BUILD)/dom_test \
	    tests/dom_test.c kernel/dom.c kernel/html.c kernel/css.c kernel/url.c
	$(BUILD)/dom_test
	cc -O1 -g -fsanitize=address,undefined -fno-math-errno -Wall -Wextra -Wno-builtin-declaration-mismatch \
	    -o $(BUILD)/layout_test tests/layout_test.c kernel/layout.c kernel/dom.c kernel/html.c \
	    kernel/css.c kernel/url.c
	$(BUILD)/layout_test
	$(PYTHON) tools/embed.py kernel/domlib.js domlib_js $(BUILD)/domlib.inc
	cc -O1 -g -fsanitize=address,undefined -fno-math-errno -Wall -Wextra -I$(BUILD) \
	    -o $(BUILD)/script_test tests/script_test.c kernel/dom_js.c kernel/dom.c \
	    kernel/html.c kernel/css.c kernel/url.c kernel/layout.c $(JS_ENGINE)
	$(BUILD)/script_test

clean:
	rm -rf $(BUILD)

-include $(wildcard $(BUILD)/*.d)
