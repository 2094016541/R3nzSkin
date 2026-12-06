"""Offline check of the new stack-layout verifier against the real dump.

Source of truth: the 20:30 real-machine BLOCK DUMP. It is the only place the
actual bytes of CharacterDataStack have ever been observed, so the verifier
must be tested against exactly those bytes -- not against assumptions.

The dump was taken with block = player + 0x35D8, and strOff = 0x88.
We assert:

  1. The verifier REJECTS player+0x35D8 (the artefact base). If it accepted it,
     the alignment fix would not have been needed and skinning would already work.
  2. The verifier ACCEPTS player+0x3648 (the true base). Everything the SDK
     declares must line up there: empty vector, AString "Jinx", skin 0, gear -1.

If either assertion fails, the code is wrong, not the test.
"""
import struct

PLAYER = 0x97907030
DUMP_BASE = 0x9790A608          # block address the dump was taken at
DUMP = {
    0x000: (0x0000000000000000, 0x0000000092E27040, 0x0000000092E28EA0, 0x0000000092E28EA0),
    0x020: (0x00000000678E21F0, 0x00000000678E21F0, 0x441B000000000000, 0x00000201441B0000),
    0x040: (0x00000000678E21F0, 0x0000000000000000, 0x0000000000000000, 0x0000000000000000),
    0x060: (0x0000000000000000, 0x000002D400000000, 0x0000000000000000, 0x0000000000000000),
    0x080: (0x0000000000000000, 0x0000000026B10CB0, 0x0000000500000004, 0x0000000141896B35),
    0x0A0: (0x0000000000000000, 0x0000000000000000, 0x0000000141896B35, 0x0000000000000000),
    0x0C0: (0x0000000141896B35, 0x0000000000000000, 0x0000000000000000, 0x0000000141896B35),
    0x0E0: (0x0000000000000000, 0x0000000141896B35, 0x0000000000000000, 0x0000000000000000),
    0x100: (0x0000030101010001, 0x000003FF00000019, 0x0000000000000000, 0x0000000000000000),
    0x120: (0x0000032000000001, 0x00000000678E21F0, 0x00000000678E21F0, 0x00000000678E21F0),
    0x140: (0x00000000678E21F0, 0x00000000678E21F0, 0x0000000000000000, 0x0000000000000000),
    0x160: (0x0000034300000300, 0x0000000000000000, 0x0000000000000000, 0x0000034300000300),
    0x180: (0x0000000000000000, 0x0000000000000000, 0x0000000000000000, 0x000000000000000F),
    0x1A0: (0x0000000097907B78, 0x000000003DAAAAAB, 0x0000034300000000, 0xB5FFFFFEA967F6D8),
    0x1C0: (0x000000010A192D12, 0xBC00400000000B61, 0x0000000040000151, 0x000000003F800000),
    0x1E0: (0x0000000000000000, 0x4422000000000000, 0x43B400004336505A, 0x4421740241CADB25),
}

# Build a flat byte map.
memory = {}
for row, qwords in DUMP.items():
    for i, q in enumerate(qwords):
        memory[row + i * 8] = q

def read_qword(off):
    if off not in memory:
        raise KeyError(f"0x{off:X} not present in dump")
    return memory[off]

def qword_lo(q):
    return q & 0xFFFFFFFF

def qword_hi(q):
    return (q >> 32) & 0xFFFFFFFF

# The Jinx string lives at 0x26B10CB0 (outside the dump). The AString there
# is (ptr=0x26B10CB0, len=4, cap=5) and the bytes are "Jinx\0".
JINX_ADDR = 0x26B10CB0

def verify(rel):
    """Mirror verify_stack_layout() for block = DUMP_BASE + rel."""
    base_skin = rel + 0x18
    skin_at = base_skin + 0x20
    gear_at = base_skin + 0x84

    # 1) vector triple at rel+0x00
    vb = read_qword(rel + 0x00)
    ve = read_qword(rel + 0x08)
    vc = read_qword(rel + 0x10)
    if not (vb == 0 and ve == 0 and vc == 0):
        if not (vb <= ve <= vc):
            return False, "vector triple not monotonic"

    # 2) AString at rel+0x18: qword holds ptr, next qword holds len|cap
    try:
        ptr_q = read_qword(base_skin + 0x00)
        lencap = read_qword(base_skin + 0x08)
    except KeyError:
        return False, "AString out of dump"
    ptr = qword_lo(ptr_q)
    length = qword_lo(lencap)
    cap = qword_hi(lencap)
    if ptr != JINX_ADDR:
        return False, f"AString ptr 0x{ptr:X} != 0x{JINX_ADDR:X}"
    if not (3 <= length <= 39):
        return False, f"length {length} out of range"
    if not (length <= cap <= 64):
        return False, f"cap {cap} out of range"

    # 3) skin int32 at base_skin+0x20
    try:
        skin_q = read_qword(skin_at & ~0x7)
    except KeyError:
        return False, "skin out of dump"
    skin = qword_lo(skin_q) if (skin_at & 0x7) == 0 else qword_hi(skin_q)
    if not (0 <= skin <= 200):
        return False, f"skin {skin} out of range"

    # 4) gear int8 at base_skin+0x84
    try:
        gear_q = read_qword(gear_at & ~0x7)
    except KeyError:
        return False, "gear out of dump"
    byte_index = gear_at & 0x7
    gear = (gear_q >> (8 * byte_index)) & 0xFF
    if gear > 127:
        gear -= 256
    if not (-1 <= gear <= 15):
        return False, f"gear {gear} out of range"

    return True, f"AString=Jinx len={length} cap={cap} skin={skin} gear={gear}"

print("=== verifier against the real 20:30 dump ===\n")

for rel, label, expect in (
        (0x70, "player+0x3648 (true base per dump)", True),
        (0x00, "player+0x35D8 (artefact base)",      False),
):
    ok, detail = verify(rel)
    verdict = "ACCEPT" if ok else "REJECT"
    mark = "OK " if ok == expect else "BAD"
    print(f"[{mark}] {label}")
    print(f"       -> {verdict}: {detail}")
    print(f"       expected {'ACCEPT' if expect else 'REJECT'}")
    print()

print("=== field cross-check at the true base (rel=0x70) ===")
print(f"  vector begin/end/cap : "
      f"0x{read_qword(0x70):X} / 0x{read_qword(0x78):X} / 0x{read_qword(0x80):X}")
print(f"  base_skin.model      : block+0x18 (dump+0x88) AString ptr -> 'Jinx'")
print(f"  base_skin.skin       : block+0x38 (dump+0xA8)")
print(f"  base_skin.gear       : block+0x9C (dump+0x10C)")
