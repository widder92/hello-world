#!/bin/sh
# Bootet HelloOS in QEMU (UEFI, ohne Bildschirmfenster), bedient die Shell über
# die serielle Schnittstelle und prüft, ob die erwarteten Ausgaben erscheinen.
#
# Aufruf: smoke-test.sh [image] [weitere QEMU-Optionen ...]
set -u

IMAGE="${1:-build/helloos.img}"
[ $# -gt 0 ] && shift
QEMU="${QEMU:-qemu-system-x86_64}"
OVMF="${OVMF:-/usr/share/ovmf/OVMF.fd}"

if [ ! -f "$OVMF" ]; then
    echo "UEFI-Firmware nicht gefunden: $OVMF (Paket 'ovmf' installieren" \
         "oder OVMF=/pfad/zu/OVMF.fd setzen)"
    exit 1
fi

DIR="$(mktemp -d)"
LOG="$DIR/serial.log"
FIFO="$DIR/input"
mkfifo "$FIFO"
: > "$LOG"

# Das Image steckt als USB-Stick am xHCI-Controller; QEMUs eingebautes Netz
# ("user") liefert DHCP und einen anpingbaren Router - auch ohne Internet.
# Gearbeitet wird auf einer Kopie, damit das Original unverändert bleibt.
cp "$IMAGE" "$DIR/stick.img"
start_qemu() {
    : > "$LOG"
    timeout 180 "$QEMU" -machine q35 -m 256 -bios "$OVMF" -device qemu-xhci \
        -drive if=none,id=stick,format=raw,file="$DIR/stick.img" \
        -device usb-storage,drive=stick \
        -netdev user,id=net0 -device e1000e,netdev=net0 -display none \
        -serial stdio -no-reboot "$@" < "$FIFO" > "$LOG" 2>&1 &
    QEMU_PID=$!
    exec 3> "$FIFO"
}
start_qemu "$@"
trap 'exec 3>&-; kill "$QEMU_PID" 2>/dev/null; rm -rf "$DIR"' EXIT

# Wartet (höchstens $2 Sekunden), bis der Text in der Ausgabe auftaucht.
wait_for() {
    tries=$(( ${2:-20} * 10 ))
    until grep -q -- "$1" "$LOG"; do
        tries=$((tries - 1))
        [ "$tries" -le 0 ] && return 1
        sleep 0.1
    done
}

failed=0
expect() {
    if wait_for "$1" "${2:-20}"; then
        echo "  ok      $1"
    else
        echo "  FEHLT   $1"
        failed=1
    fi
}

echo "Starte HelloOS in QEMU ..."
expect "HelloOS: Start über UEFI" 90
expect "Multitasking gestartet" 30
expect "helloos> " 30

printf 'info\nmem\ndate\n' >&3
expect "HelloOS 0.35 (x86-64, UEFI"
expect "Speicherkarte der Firmware"

printf 'write test.txt Hallo Welt\nappend test.txt Zeile zwei\ncat test.txt\nls\n' >&3
expect "Zeile zwei"
expect "22 Bytes  test.txt"

printf 'spawn counter 2\n' >&3
expect "Task gestartet (PID"
expect "\] 2 von 2"

printf 'spawn burn\nstart monitor\n' >&3
sleep 2
printf 'ps\n' >&3
expect "heizung"
expect "monitor"
BURN_PID="$(grep heizung "$LOG" | tail -1 | awk '{print $1}')"
printf 'kill %s\n' "$BURN_PID" >&3
expect "Task $BURN_PID beendet"

# Umbenennen und Papierkorb: Was darin liegt, zählt nicht mehr zu den Dateien
printf 'ren test.txt probe.txt\npapierkorb hinein probe.txt\npapierkorb\nls\n' >&3
expect "22 Bytes  probe.txt"
expect "1 Datei(en) im Papierkorb"
expect "^1 Datei(en),"
printf 'papierkorb zurück probe.txt\nrm probe.txt\ncat probe.txt\nuptime\n' >&3
expect "probe.txt ist wieder da"
expect "Datei nicht gefunden: probe.txt"
expect "Laufzeit: 00:0"

# Datenträger und Netzwerk
expect "Adresse 10.0.2.15 per DHCP erhalten" 30
printf 'disk\nping 10.0.2.2\n' >&3
expect "Startdatei EFI/BOOT/BOOTX64.EFI"
expect "4 von 4 Paketen beantwortet"

# Ton: Ohne Soundkarte bleibt es still - und der Befehl sagt das
printf 'sound\n' >&3
expect "Kein Ton: keine unterstützte Soundkarte"

# Dateiübertragung: ohne Angaben erklärt sich der Befehl
printf 'sftp\n' >&3
expect "Aufruf: sftp <benutzer>@<server>"

# Claude: ohne Schlüssel gibt es eine klare Meldung und keinen Netzzugriff
printf 'claude\nclaude hallo\n' >&3
expect "Schlüssel: nicht gesetzt"
expect "Es ist kein API-Schlüssel hinterlegt"

# Eigene Dateien werden auf dem Stick gesichert ...
expect "Dateien: 0 vom USB-Stick geladen" 30
printf 'write bleibt.txt dauerhaft gespeichert\nls\n' >&3
expect "2 Datei(en), gesichert auf dem Datenträger"
printf 'write weg.txt doch noch gebraucht\npapierkorb hinein weg.txt\n' >&3
expect "weg.txt liegt im Papierkorb"

# ... auch in Unterordnern; dazu Verschieben, Kopieren und Namen mit Leerzeichen
printf 'mkdir Urlaub\ncd Urlaub\nmkdir "Alte Listen"\nwrite "Alte Listen/packen.txt" Zelt und Kocher\n' >&3
expect "helloos:Urlaub> "
printf 'cp "Alte Listen/packen.txt" neu.txt\nmv neu.txt /\ncd ..\nren neu.txt plan.txt\nls\n' >&3
expect "Kopiert nach /Urlaub/neu.txt"
expect "Verschoben nach /neu.txt"
expect "<Ordner>  Urlaub/"
expect "3 Datei(en), 1 Ordner, gesichert auf dem Datenträger"
printf 'write .htaccess Options -Indexes\nrm Urlaub\nmv Urlaub "Urlaub/Alte Listen"\ncat Urlaub\n' >&3
expect "Der Ordner ist nicht leer"
expect "Verschieben geht nicht"
expect "Urlaub ist ein Ordner"
printf 'mkdir Kram\nwrite Kram/zettel.txt im Papierkorb\npapierkorb hinein Kram\npapierkorb\n' >&3
expect "1 Datei(en) und 1 Ordner im Papierkorb"

# Einstellungen gelten auch nach dem nächsten Start
printf 'keymap us\n' >&3
expect "Tastaturbelegung: us"

printf 'shutdown\n' >&3
expect "System wird heruntergefahren"
if wait "$QEMU_PID"; then
    echo "  ok      QEMU hat sich nach dem Herunterfahren beendet"
else
    echo "  FEHLT   sauberes Herunterfahren"
    failed=1
fi

# ... und sind nach einem Neustart wieder da, auch der Papierkorb.
echo "Starte HelloOS ein zweites Mal ..."
exec 3>&-
start_qemu "$@"
expect "Dateien: 4 vom USB-Stick geladen" 120
printf 'cat bleibt.txt\ncat .htaccess\npapierkorb zurück weg.txt\ncat weg.txt\n' >&3
expect "^dauerhaft gespeichert"
expect "^Options -Indexes"
expect "^doch noch gebraucht"
printf 'cat "urlaub/alte listen/packen.txt"\npapierkorb zurück Kram\ncat Kram/zettel.txt\nkeymap\n' >&3
expect "^Zelt und Kocher"
expect "^im Papierkorb"
expect "Aktuelle Tastaturbelegung: us"
printf 'shutdown\n' >&3
expect "System wird heruntergefahren"
wait "$QEMU_PID"

if [ "$failed" -ne 0 ]; then
    echo
    echo "--- Ausgabe der seriellen Konsole ---"
    cat "$LOG"
    echo "Test fehlgeschlagen."
    exit 1
fi
echo "Alle Tests bestanden."
