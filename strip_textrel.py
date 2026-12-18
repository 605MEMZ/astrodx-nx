"""Remove the DT_TEXTREL entry from a linked ELF's .dynamic array.

Used together with switch_notextrel.ld: that script moves the image's
relocatable read-only data (.rodata and friends) into the writable PT_LOAD, so
no relocation lands in read-only memory at load time and the flag is simply
wrong.  ld emits it anyway, because it classifies sections by their own flags.

ld 2.4x writes the array without a trailing DT_NULL (the size terminates it),
so the entry cannot just be zeroed in place: that would truncate the array for
any consumer that stops at the first NUL and lose BIND_NOW / FLAGS_1 /
RELACOUNT.  Instead the DT_TEXTREL slot is swapped with the last entry and the
last slot becomes the terminator.
"""
import struct
import sys

path = sys.argv[1]
d = bytearray(open(path, "rb").read())
assert d[:4] == b"\x7fELF" and d[4] == 2

e_shoff, = struct.unpack_from("<Q", d, 0x28)
e_shentsize, e_shnum, e_shstrndx = struct.unpack_from("<HHH", d, 0x3A)
secs = []
for i in range(e_shnum):
    o = e_shoff + i * e_shentsize
    secs.append(list(struct.unpack_from("<IIQQQQIIQQ", d, o)))
strtab = secs[e_shstrndx][4]

def cstr(off):
    e = d.index(b"\0", off)
    return bytes(d[off:e]).decode("ascii", "replace")

dyn = None
for s in secs:
    if cstr(strtab + s[0]) == ".dynamic":
        dyn = s
        break
assert dyn, "no .dynamic"
off, size = dyn[4], dyn[5]
n = size // 16

entries = [list(struct.unpack_from("<qQ", d, off + i * 16)) for i in range(n)]
print("dynamic entries: %d" % n)

idx = [i for i, e in enumerate(entries) if e[0] == 0x16]
if not idx:
    print("no DT_TEXTREL -- nothing to do")
    sys.exit(0)

i = idx[0]
print("DT_TEXTREL at index %d (last entry tag = 0x%x)" % (i, entries[n - 1][0]))
entries[i], entries[n - 1] = entries[n - 1], entries[i]
entries[n - 1] = [0, 0]

for j in range(n):
    struct.pack_into("<qQ", d, off + j * 16, entries[j][0], entries[j][1])

tags = [e[0] for e in entries]
assert tags.count(0) == 1 and tags[-1] == 0, tags
assert 0x16 not in tags, tags
assert 0x18 in tags and 0x6ffffffb in tags and 0x6ffffff9 in tags, tags

open(path, "wb").write(d)
print("ok: %d live entries, terminator at the end, BIND_NOW/FLAGS_1/RELACOUNT kept"
      % (n - 1))
