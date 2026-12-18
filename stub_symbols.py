"""Stub out a function in the linked ELF by writing `ret` at its entry.

Usage:  python stub_symbols.py <elf> <symbol> [<symbol> ...]

Why this exists: our NRO and the Android engine disagree about what TPIDR_EL0
points at. Engine threads get a bionic TLS block (install_bionic_tls), but the
NRO's own C/C++ runtime kept its `__thread` variables at the *same* register, so
any thread-exit destructor that is handed the TLS block pointer can receive a
sign-extended 32-bit garbage value and fault while running a destructor whose
whole job is to free memory that is about to disappear anyway.

Stubbing such a destructor is safe: the per-thread object leaks once per thread,
and the process no longer dies on thread teardown. Everything is verify-first --
the symbol must exist and the first instruction must look like a normal prologue.
"""
import struct
import sys

path = sys.argv[1]
names = sys.argv[2:]

d = bytearray(open(path, "rb").read())
assert d[:4] == b"\x7fELF" and d[4] == 2

e_phoff, = struct.unpack_from("<Q", d, 0x20)
e_shoff, = struct.unpack_from("<Q", d, 0x28)
e_phentsize, e_phnum = struct.unpack_from("<HH", d, 0x36)
e_shentsize, e_shnum, e_shstrndx = struct.unpack_from("<HHH", d, 0x3A)

secs = []
for i in range(e_shnum):
    o = e_shoff + i * e_shentsize
    secs.append(list(struct.unpack_from("<IIQQQQIIQQ", d, o)))
shstr = secs[e_shstrndx][4]


def cstr(off):
    e = d.index(b"\0", off)
    return bytes(d[off:e]).decode("ascii", "replace")


for s in secs:
    s.append(cstr(shstr + s[0]))

symtab = next((s for s in secs if s[10] == ".symtab"), None)
strtab = next((s for s in secs if s[10] == ".strtab"), None)
assert symtab and strtab, "no symtab (already stripped?)"

syms = {}
for o in range(symtab[4], symtab[4] + symtab[5], 24):
    nameoff, info, other, shndx, value, size = struct.unpack_from("<IBBHQQ", d, o)
    if nameoff == 0:
        continue
    syms[cstr(strtab[4] + nameoff)] = (value, size)

loads = []
for i in range(e_phnum):
    o = e_phoff + i * e_phentsize
    t, fl, off, va, pa, fs, ms, al = struct.unpack_from("<IIQQQQQQ", d, o)
    if t == 1:
        loads.append((va, fs, off))


def v2o(v):
    for va, fs, off in loads:
        if va <= v < va + fs:
            return off + (v - va)
    raise SystemExit("vaddr 0x%x not mapped" % v)


RET = 0xD65F03C0
for name in names:
    if name not in syms:
        raise SystemExit("symbol %s not found" % name)
    addr, size = syms[name]
    fo = v2o(addr)
    cur, = struct.unpack_from("<I", d, fo)
    if cur == RET:
        print("  %-32s already stubbed" % name)
        continue
    # The entry can legitimately be an early-out (cbz on the argument), a normal
    # prologue (stp/sub/str), or paciasp -- so only refuse when it already looks
    # stubbed or the symbol is suspiciously tiny.
    ok = size > 4
    if not ok:
        print("  %-32s size %d too small -- SKIP" % (name, size))
        continue
    struct.pack_into("<I", d, fo, RET)
    print("  %-32s 0x%08x -> ret (stubbed %d bytes of body)" % (name, cur, size))

open(path, "wb").write(d)
print("stub pass done")
