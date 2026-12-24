#!/usr/bin/env python3
"""Prüft das Lesen, Benutzen und Erzeugen von SSH-Schlüsseldateien (kernel/sshkey.c).

Die Schlüssel erzeugt das Paket "cryptography" in allen Formaten, die es gibt;
es prüft auch jede Unterschrift. Ist ssh-keygen installiert, kommen dessen
Dateien dazu, und es muss umgekehrt lesen können, was HelloOS schreibt.

Aufruf (im Verzeichnis os/): python3 tests/sshkey_test.py build/sshkey_test
"""
import base64
import os
import random
import shutil
import subprocess
import sys
import tempfile

from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import dsa, ec, ed25519, padding, rsa, utils

rng = random.Random(20261224)
tasks = []                              # (Befehl, Prüfung, Beschreibung)
ENCODING = serialization.Encoding
FORMAT = serialization.PrivateFormat
PLAIN = serialization.NoEncryption()


def hexs(data):
    return data.hex() if data else "-"


def task(command, fields, check, note):
    tasks.append((" ".join([command] + [f if isinstance(f, str) else hexs(f) for f in fields]),
                  check, note))


def ssh_strings(blob):
    parts = []
    while blob:
        n = int.from_bytes(blob[:4], "big")
        assert len(blob) >= 4 + n
        parts.append(blob[4:4 + n])
        blob = blob[4 + n:]
    return parts


def public_blob(public):
    line = public.public_bytes(ENCODING.OpenSSH, serialization.PublicFormat.OpenSSH)
    return base64.b64decode(line.split()[1])


def signature_fits(public, algorithm, signature, message):
    name, value = ssh_strings(signature)
    if name.decode() != algorithm:
        return False
    if isinstance(public, ed25519.Ed25519PublicKey):
        public.verify(value, message)
    elif isinstance(public, rsa.RSAPublicKey):
        public.verify(value, message, padding.PKCS1v15(), hashes.SHA256())
    else:
        r, s = (int.from_bytes(part, "big", signed=True) for part in ssh_strings(value))
        hash_alg = hashes.SHA384() if public.curve.name == "secp384r1" else hashes.SHA256()
        public.verify(utils.encode_dss_signature(r, s), message, ec.ECDSA(hash_alg))
    return True                         # sonst gab es schon eine Ausnahme


def readable(public, message):
    """Muss gelesen werden, den richtigen Schlüssel ergeben und richtig unterschreiben."""
    def check(answer):
        result, algorithm, blob, signature, secret = answer.split(" ")
        return (result == "OK" and secret == "1" and bytes.fromhex(blob) == public_blob(public) and
                signature_fits(public, algorithm, bytes.fromhex(signature), message))
    return check


def refused(result, words, secret):
    """Muss abgelehnt werden, mit diesen Worten in der Erklärung."""
    return lambda answer: (answer.startswith(result + " ") and words in answer and
                           answer.endswith(" %d" % secret))


def good(text, public, note, password=b""):
    message = bytes(rng.getrandbits(8) for _ in range(rng.randrange(1, 300)))
    task("read", [text, password, message], readable(public, message), note)


keys = [("Ed25519", ed25519.Ed25519PrivateKey.generate()) for _ in range(12)]
keys += [("P-256", ec.generate_private_key(ec.SECP256R1())) for _ in range(12)]
keys += [("P-384", ec.generate_private_key(ec.SECP384R1())) for _ in range(6)]
# Geheime Werte mit Nullen am Anfang sind in den Dateien kürzer.
keys += [("P-256, kurz", ec.derive_private_key(rng.getrandbits(bits) | 1, ec.SECP256R1()))
         for bits in (240, 255, 100, 7)]
keys += [("RSA-%d" % bits, rsa.generate_private_key(65537, bits)) for bits in (2048, 2048, 3072, 4096)]
keys += [("RSA, Exponent 3", rsa.generate_private_key(3, 2048))]

for name, key in keys:
    public = key.public_key()
    formats = [("OpenSSH", FORMAT.OpenSSH), ("PKCS#8", FORMAT.PKCS8)]
    if not name.startswith("Ed"):
        formats.append(("PEM", FORMAT.TraditionalOpenSSL))
    for format_name, form in formats:
        text = key.private_bytes(ENCODING.PEM, form, PLAIN)
        note = "%s als %s" % (name, format_name)
        good(text, public, note)
        good(b"\n  Kommentar davor\r\n" + text.replace(b"\n", b"\r\n") + b"danach\r\n", public,
             note + ", mit CR LF", b"unnoetig")
        task("damage", [text, b"", "%d" % (60 if name.startswith("RSA") else 150)],
             lambda answer: answer == "ok", note + ", beschädigt")
        if form != FORMAT.OpenSSH:
            locked = key.private_bytes(ENCODING.PEM, form, serialization.BestAvailableEncryption(b"x"))
            task("read", [locked, b"x"], refused("BAD", "ssh-keygen -p -f", 1), note + ", geschützt")
    line = public.public_bytes(ENCODING.OpenSSH, serialization.PublicFormat.OpenSSH)
    task("read", [line + b" ich@pc\n"], refused("BAD", "nur der öffentliche Teil", 0),
         name + ", öffentlicher Teil")
    pem = public.public_bytes(ENCODING.PEM, serialization.PublicFormat.SubjectPublicKeyInfo)
    task("read", [pem], refused("BAD", "nur der öffentliche Teil", 0), name + ", öffentlich als PEM")

# --- Was hier nicht geht, wird erklärt --------------------------------------------------
for name, key, words in (
        ("RSA-1024", rsa.generate_private_key(65537, 1024), "2048 bis 4096"),
        ("RSA-5120", rsa.generate_private_key(65537, 5120), "2048 bis 4096"),
        ("P-521", ec.generate_private_key(ec.SECP521R1()), "nur Ed25519")):
    for form in (FORMAT.OpenSSH, FORMAT.PKCS8, FORMAT.TraditionalOpenSSL):
        task("read", [key.private_bytes(ENCODING.PEM, form, PLAIN)], refused("BAD", words, 1), name)
old = dsa.generate_private_key(2048)
task("read", [old.private_bytes(ENCODING.PEM, FORMAT.TraditionalOpenSSL, PLAIN)],
     refused("BAD", "nur Ed25519", 1), "DSA")
task("read", [b"PuTTY-User-Key-File-3: ssh-ed25519\r\nEncryption: none\r\n"],
     refused("BAD", "PuTTYgen", 1), "PuTTY")
task("read", [b""], refused("BAD", "keine Schlüsseldatei", 0), "leer")
task("read", [b"<html>-----BEGIN</html>"], refused("BAD", "keine Schlüsseldatei", 0), "Webseite")
task("read", [b"A" * 16385], refused("BAD", "keine Schlüsseldatei", 0), "zu groß")
sample = keys[0][1].private_bytes(ENCODING.PEM, FORMAT.OpenSSH, PLAIN)
task("read", [sample[:200]], refused("BAD", "fehlt das Ende", 1), "abgeschnitten")

# Passt der öffentliche Teil nicht zum geheimen, darf nichts damit unterschrieben werden.
body = bytearray(base64.b64decode(b"".join(sample.splitlines()[1:-1])))
position = bytes(body).rindex(public_blob(keys[0][1].public_key())[-32:])
body[position] ^= 1
mixed = b"-----BEGIN OPENSSH PRIVATE KEY-----\n" + base64.b64encode(body) + \
        b"\n-----END OPENSSH PRIVATE KEY-----\n"
good(mixed.replace(base64.b64encode(body), base64.b64encode(bytes(body[:position]) + bytes(
    [body[position] ^ 1]) + bytes(body[position + 1:]))), keys[0][1].public_key(), "in einer Zeile")
inner = bytes(body).index(public_blob(keys[0][1].public_key())[-32:], 90)
wrong = bytearray(body)
wrong[position] ^= 1
wrong[inner] ^= 1
task("read", [mixed.replace(base64.b64encode(body), base64.b64encode(wrong))],
     refused("BAD", "beschädigt", 1), "fremder öffentlicher Teil")

# --- Eigene Schlüssel ----------------------------------------------------------------------
PASSWORDS = [b"", b"geheim", "Schlüssel mit Umlaut 1!".encode(), b"x" * 120]
created = {}


def remember(password):
    def check(answer):
        secret, public = (bytes.fromhex(part) for part in answer.split(" "))
        if any(secret == other for other, _ in created.values()):
            return False
        created[password] = (secret, public)
        kind, blob, comment = public.decode().split()
        return kind == "ssh-ed25519" and comment == "helloos" and public.endswith(b"\n") and \
            len(base64.b64decode(blob)) == 51 and max(map(len, secret.splitlines())) <= 70
    return check


for password in PASSWORDS:
    task("create", [password], remember(password), "erzeugen")


def run(binary, todo):
    result = subprocess.run([binary], input="\n".join(t[0] for t in todo) + "\n",
                            capture_output=True, text=True)
    answers = result.stdout.splitlines()
    failures = 0
    for (_, check, note), answer in zip(todo, answers):
        try:
            fine = check(answer)
        except Exception as error:      # auch eine falsche Unterschrift landet hier
            fine = False
            answer += " (%r)" % error
        if not fine:
            failures += 1
            if failures <= 10:
                print("FEHLER: %s\n  erhalten %s" % (note, answer[:200]))
    if result.returncode or len(answers) != len(todo):
        print("FEHLER: %d Antworten auf %d Aufgaben\n%s"
              % (len(answers), len(todo), result.stderr[-3000:]))
        failures += 1
    return failures


def keygen(folder, *args):
    subprocess.run(["ssh-keygen", "-q"] + list(args), check=True, cwd=folder,
                   stdin=subprocess.DEVNULL, capture_output=True)


def main():
    binary = sys.argv[1]
    failures = run(binary, tasks)
    count = len(tasks)

    # Zweite Runde: was HelloOS geschrieben hat, und was ssh-keygen dazu sagt
    tasks.clear()
    folder = tempfile.mkdtemp()
    tool = shutil.which("ssh-keygen")
    try:
        for i, (password, (secret, public)) in enumerate(created.items()):
            key = serialization.load_ssh_public_key(public)
            good(secret, key, "eigener Schlüssel", password)
            task("memory", [secret, password], lambda answer: answer == "ok", "kein Speicher")
            if password:
                task("read", [secret], refused("PROTECTED", "mit einem Passwort", 1), "ohne Passwort")
                task("read", [secret, password + b"x"], refused("WRONG", "passt nicht", 1), "falsch")
            if tool:
                path = os.path.join(folder, "eigener%d" % i)
                with open(os.open(path, os.O_WRONLY | os.O_CREAT, 0o600), "wb") as f:
                    f.write(secret)
                shown = subprocess.run([tool, "-y", "-P", password.decode(), "-f", path],
                                       capture_output=True)
                if shown.stdout.split()[:2] != public.split()[:2]:
                    print("FEHLER: ssh-keygen liest den eigenen Schlüssel nicht:", shown.stderr)
                    failures += 1
                count += 1
        for i, args in enumerate([["-t", "ed25519"], ["-t", "ecdsa"], ["-t", "ecdsa", "-b", "384"],
                                  ["-t", "rsa", "-b", "2048"], ["-t", "ed25519", "-Z", "aes128-ctr"],
                                  ["-t", "ed25519", "-Z", "aes192-ctr"]] if tool else []):
            for password in ("", "Straße 7"):
                path = os.path.join(folder, "k%d%d" % (i, bool(password)))
                keygen(folder, *args, "-a", "3", "-N", password, "-f", path)
                with open(path, "rb") as f, open(path + ".pub", "rb") as p:
                    text, key = f.read(), serialization.load_ssh_public_key(p.read())
                good(text, key, "ssh-keygen %s" % args, password.encode())
                if password:
                    task("read", [text, b"falsch"], refused("WRONG", "passt nicht", 1), "falsch")
        if tool:
            path = os.path.join(folder, "cbc")
            keygen(folder, "-t", "ed25519", "-Z", "aes256-cbc", "-N", "geheim", "-f", path)
            with open(path, "rb") as f:
                task("read", [f.read(), b"geheim"], refused("BAD", "ssh-keygen -p -Z aes256-ctr", 1),
                     "aes256-cbc")
        failures += run(binary, tasks)
        count += len(tasks)
    finally:
        shutil.rmtree(folder)

    print("Schlüsseldateien: %d Prüfungen, %d Fehler%s"
          % (count, failures, "" if tool else " (ssh-keygen fehlt: ohne dessen Dateien)"))
    sys.exit(1 if failures else 0)


if __name__ == "__main__":
    main()
