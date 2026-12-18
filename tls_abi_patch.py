"""Patch the legacy libnx TLS slot offset (+0x108 -> +0x180).

FW 21.0.0+ (we run 23.0.1) moved the kernel's thread_cpu_time area into
TLS+0x100..0x17F. libnx < 4.10.0 keeps its user TLS slots at +0x108, so it
collides. The upstream fix (libnx commit cad06c0) is the same in every compiler
variant: move the slot base to +0x180, the start of the real userland region.

This patch rewrites exactly the two instructions that carry the immediate -- no
pattern scanning, no guessing:

    threadTlsGet:  add x0, x1, w0, sxtw #3 ; ldr x0, [x0, #264]  -> #384
    threadTlsSet:  add x0, x2, w0, sxtw #3 ; str x1, [x0, #264]  -> #384

It fails loudly if the expected encodings are not where the symbols say.
"""
import struct
import sys

EXPECT = {
    "threadTlsGet": (0xF9408400, 0xF940C000),   # ldr x0,[x0,#264] -> #384
    "threadTlsSet": (0xF9008401, 0xF900C001),   # str x1,[x0,#264] -> #384
}

path = sys.argv[1]
d = bytearray(open(path, "rb").read())
assert d[:4] == b"\x7fELF" and d[4] == 2, "not ELF64"

e_phoff, = struct.unpack_from("<Q", d, 0x20)
e_shoff, = struct.unpack_from("<Q", d, 0x28)
e_phentsize, e_phnum = struct.unpack_from("<HH", d, 0x36)
e_shentsize, e_shnum, e_shstrndx = struct.unpack_from("<HHH", d, 0x3A)

# section headers -> locate .symtab/.strtab
secs = []
for i in range(e_shnum):
    o = e_shoff + i * e_shentsize
    secs.append(list(struct.unpack_from("<IIQQQQIIQQ", d, o)))

def cstr(buf, off):
    e = buf.index(b"\0", off)
    return bytes(buf[off:e]).decode("ascii", "replace")

shstr = secs[e_shstrndx]
shstr_name = cstr(d, shstr[4] + 0)  # not needed
strtab_off = shstr[4]
symtab = None
symstr = None
for s in secs:
    nm = cstr(d, strtab_off + s[0])
    if nm == ".symtab":
        symtab = (s[4], s[5], s[9])       # offset, size, entsize
    elif nm == ".strtab":
        symstr = (s[4], s[5])
assert symtab and symstr, "no symtab (already stripped?)"

sym_off, sym_size, sym_ent = symtab
str_off = symstr[0]
syms = {}
for o in range(sym_off, sym_off + sym_size, sym_ent):
    nameoff, info, other, shndx, value, size = struct.unpack_from("<IBBHQQ", d, o)
    if nameoff == 0:
        continue
    n = cstr(d, str_off + nameoff)
    if n in EXPECT:
        syms[n] = (value, size)

# program headers for vaddr -> file offset
loads = []
for i in range(e_phnum):
    o = e_phoff + i * e_phentsize
    p_type, p_flags, p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_align = \
        struct.unpack_from("<IIQQQQQQ", d, o)
    if p_type == 1:
        loads.append((p_vaddr, p_filesz, p_offset))

def v2o(vaddr):
    for va, sz, off in loads:
        if va <= vaddr < va + sz:
            return off + (vaddr - va)
    raise SystemExit("vaddr 0x%x not in any PT_LOAD" % vaddr)

print("ELF: %s" % path)
patched = 0
for name, (old, new) in EXPECT.items():
    if name not in syms:
        raise SystemExit("symbol %s missing" % name)
    addr, size = syms[name]
    fo = v2o(addr)
    for delta, want in ((8, old),):
        cur, = struct.unpack_from("<I", d, fo + delta)
        print("  %-14s vaddr=0x%-8x size=0x%-3x insn@+%d = 0x%08x (expect 0x%08x)"
              % (name, addr, size, delta, cur, want))
        if cur != want:
            raise SystemExit("unexpected instruction; refusing to patch")
        struct.pack_into("<I", d, fo + delta, new)
        patched += 1

open(path, "wb").write(d)
print("patched %d instruction(s); new slot base = +0x180" % patched)
