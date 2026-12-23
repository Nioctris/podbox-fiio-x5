#!/usr/bin/env python3
"""Make factory.x5, which the stock firmware of the FiiO X5 starts from a card.

Usage: make_factory.py ROCKBOX.X5 RECOVERY FACTORY.X5

RECOVERY holds the hwstub recovery stub that Select + Shortcuts + Back start:
either the stub itself or a factory.x5 that has it, such as
release/sd-factory-v5/factory.x5 of github.com/shaggitza/fiio-x5-open.
Needs mipsel-elf-gcc; CROSS gives another prefix than mipsel-elf-.
"""
import hashlib, os, subprocess, sys, tempfile
from pathlib import Path

LOADER, ROCKBOX, RECOVERY = 0x80001000, 0x80004000, 0x80300000
STUB_SIZE = 0x3194
STUB_SHA256 = "e302fe3e3a6313b4cb38f8344c12276804388eed8046956bc666a403840b09d5"
CFLAGS = ("-Os -std=c99 -ffreestanding -fno-builtin -fno-stack-protector -mips32 "
          "-EL -msoft-float -mno-abicalls -fno-pic -G0 -Wall -Wextra -Werror "
          "-ffunction-sections -fdata-sections").split()
LDFLAGS = "-nostdlib -Wl,-T,linker.ld -Wl,--build-id=none -Wl,--gc-sections".split()


def code(data):
    """The stock firmware's encoding: XOR with the first 172 primes' low bytes."""
    primes, n = [], 2
    while len(primes) < 172:
        if all(n % p for p in primes):
            primes.append(n)
        n += 1
    key = bytes(p & 0xFF for p in primes)
    key *= len(data) // len(key) + 1
    size = len(data)
    return (int.from_bytes(data, "big") ^ int.from_bytes(key[:size], "big")).to_bytes(size, "big")


def stub(path):
    data = path.read_bytes()
    for d in (data, code(data)[-STUB_SIZE:]):
        if hashlib.sha256(d).hexdigest() == STUB_SHA256:
            return d
    sys.exit(f"{path}: does not have the recovery stub {STUB_SHA256[:12]}...")


def image(name, data):
    digest = ", ".join(f"0x{b:02x}" for b in hashlib.sha256(data).digest())
    return (f"#define {name.upper()}_SIZE 0x{len(data):08x}u\n"
            f"static const uint8_t {name}_sha256[32] = {{ {digest} }};\n")


def main():
    if len(sys.argv) != 4:
        sys.exit(__doc__)
    rockbox = Path(sys.argv[1]).read_bytes()
    recovery = stub(Path(sys.argv[2]))
    if len(rockbox) > RECOVERY - ROCKBOX:
        sys.exit(f"{sys.argv[1]}: {len(rockbox)} bytes, {RECOVERY - ROCKBOX} at most")
    here, cross = Path(__file__).resolve().parent, os.environ.get("CROSS", "mipsel-elf-")
    with tempfile.TemporaryDirectory() as t:
        t = Path(t)
        (t / "images.h").write_text(image("rockbox", rockbox) + image("recovery", recovery))
        subprocess.run([cross + "gcc", *CFLAGS, "-I", t, *LDFLAGS, "-o", t / "loader.elf",
                        here / "factory-loader.c"], check=True, cwd=here)
        subprocess.run([cross + "objcopy", "-O", "binary", t / "loader.elf", t / "loader.bin"],
                       check=True)
        loader = (t / "loader.bin").read_bytes()
    if len(loader) > ROCKBOX - LOADER:
        sys.exit("the loader is too large")
    plain = (loader.ljust(ROCKBOX - LOADER, b"\0") + rockbox).ljust(RECOVERY - LOADER, b"\0") + recovery
    done = code(plain)
    assert code(done) == plain
    Path(sys.argv[3]).write_bytes(done)
    print(f"{sys.argv[3]}: {len(done)} bytes, sha256 {hashlib.sha256(done).hexdigest()}")


if __name__ == "__main__":
    main()
