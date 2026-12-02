"""只读扫描 EXE 内是否嵌入了 PE 文件（MZ...PE\\0\\0 特征）。"""
import struct
import sys

path = sys.argv[1]
buf = open(path, "rb").read()
print(f"文件大小: {len(buf)}")

hits = []
pos = 0
while True:
    idx = buf.find(b"MZ", pos)
    if idx < 0:
        break
    pos = idx + 1
    if idx + 0x40 > len(buf):
        continue
    e_lfanew = struct.unpack_from("<I", buf, idx + 0x3C)[0]
    if e_lfanew <= 0 or e_lfanew > 0x1000:
        continue
    pe_at = idx + e_lfanew
    if pe_at + 6 > len(buf):
        continue
    if buf[pe_at:pe_at + 4] != b"PE\0\0":
        continue
    machine = struct.unpack_from("<H", buf, pe_at + 4)[0]
    nsec = struct.unpack_from("<H", buf, pe_at + 6)[0]
    chars = struct.unpack_from("<H", buf, pe_at + 4 + 14)[0]
    is_dll = bool(chars & 0x2000)
    hits.append((idx, machine, nsec, is_dll))
    if len(hits) > 40:
        break

print(f"发现内嵌 PE 候选: {len(hits)}")
for off, machine, nsec, is_dll in hits:
    m = {0x14c: "x86", 0x8664: "x64"}.get(machine, hex(machine))
    print(f"  offset 0x{off:08X}  架构={m}  节区={nsec}  类型={'DLL' if is_dll else 'EXE'}")
