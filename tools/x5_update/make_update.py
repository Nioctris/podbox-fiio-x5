#!/usr/bin/env python3
"""Make a signed update for the FiiO X5 from the card folder of a build.

Usage: make_update.py CARD NUMBER OUT.x5u   the package podboxNUMBER
       make_update.py --key                 the C line for fiiox5_update_key.h

The private key is made at the first use: ~/.config/podbox-x5/update.key, or
the file that X5_UPDATE_KEY names. A player takes only the updates of the key it
was built with, so a fork puts its own line in fiiox5_update_key.h. Needs
python-cryptography. The format is in apps-ipod/screens/system/fiiox5_update.c.
"""
import hashlib, os, struct, sys
from pathlib import Path
from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey

ALIGN = 512
LAST = "factory.x5"     # changes last on the card


def key():
    path = Path(os.environ.get("X5_UPDATE_KEY") or Path.home() / ".config/podbox-x5/update.key")
    if not path.exists():
        path.parent.mkdir(parents=True, exist_ok=True, mode=0o700)
        with open(os.open(path, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600), "wb") as f:
            f.write(Ed25519PrivateKey.generate().private_bytes_raw())
        print(f"new key: {path}", file=sys.stderr)
    return Ed25519PrivateKey.from_private_bytes(path.read_bytes())


def padded(data, size):
    return data + bytes(-len(data) % size)


def package(card, number, sign):
    files = [p for p in card.rglob("*") if p.is_file()]
    names = {str(p.relative_to(card)): p for p in files}
    if LAST not in names or ".rockbox/rockbox-info.txt" not in names:
        sys.exit(f"{card}: not the card folder of a build")
    for n in names:
        if not (n == LAST or n.startswith(".rockbox/")) or n.startswith(".rockbox/update/") \
                or n in (".rockbox/config.cfg",) or set(n) & set("<\\\n"):
            sys.exit(f"{n}: does not belong in an update")
    order = sorted(n for n in names if n != LAST) + [LAST]
    data = {n: names[n].read_bytes() for n in order}
    # The places depend on the length of the list, which has them in it
    size = 0
    while True:
        at, lines = 512 + -(-size // ALIGN) * ALIGN, []
        for n in order:
            lines.append(f"{hashlib.sha256(data[n]).hexdigest()} {len(data[n])} {at} /{n}\n")
            at += -(-len(data[n]) // ALIGN) * ALIGN
        text = "".join(lines).encode()
        if len(text) == size:
            break
        size = max(size, len(text)) if len(text) > size else sys.exit("the list does not settle")
    if len(text) >= 65536 or len(order) > 1000 or at >= 128 << 20:
        sys.exit("too large for the player")
    head = struct.pack("<8s5I36s32s", b"X5UPDATE", 1, number, len(text), at, len(order),
                       f"podbox{number}".encode(), hashlib.sha256(text).digest()).ljust(448, b"\0")
    return head + sign(head) + padded(text, ALIGN) + b"".join(padded(data[n], ALIGN) for n in order)


def main():
    if sys.argv[1:] == ["--key"]:
        k = key().public_key().public_bytes_raw()
        print("static const unsigned char fiiox5_update_key[32] =\n{")
        for i in range(0, 32, 8):
            print("    " + " ".join(f"0x{b:02x}," for b in k[i:i + 8]))
        print("};")
        return
    if len(sys.argv) != 4:
        sys.exit(__doc__)
    out = Path(sys.argv[3])
    data = package(Path(sys.argv[1]), int(sys.argv[2]), key().sign)
    part = out.with_name(out.name + ".part")
    part.write_bytes(data)
    part.replace(out)
    print(f"{out}: podbox{int(sys.argv[2])}, {len(data)} bytes, "
          f"{struct.unpack('<I', data[24:28])[0]} files, {hashlib.sha256(data).hexdigest()}")


if __name__ == "__main__":
    main()
