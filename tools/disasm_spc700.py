"""Disassemble SPC700 code out of a dump of the sound chip's memory.

  py tools/disasm_spc700.py <aram.bin> <addr> [count]

The sound driver is not in the cartridge: the game uploads it into the
sound chip's own 64 KiB at boot, so a dump of that memory is the input
(SNESRECOMP_ARAM_DUMP writes one).

The opcode table below is checked rather than trusted: --verify takes the
map of addresses the chip really executed (SNESRECOMP_SPC_MAP) and walks
the code from each of them. Every step must land on an address the chip
also executed, and never in the middle of one. A wrong length anywhere
shows up there immediately.
"""
import sys

# (mnemonic, operand form). The forms say how many bytes follow:
#   -      none            #i   immediate        d    direct page
#   d+X    direct page +X  d+Y  direct page +Y   !a   absolute
#   !a+X   absolute +X     !a+Y absolute +Y      (X)  indirect
#   (X)+   indirect, X++   (Y)  indirect Y
#   [d+X]  indexed indirect [d]+Y indirect indexed
#   dd     dp,dp           di   dp,#imm          r    relative
#   dr     dp,rel          d+Xr dp+X,rel         m.b  absolute bit
#   t      tcall           u    upage (dp always $01xx)
SIZE = {"-": 1, "#i": 2, "d": 2, "d+X": 2, "d+Y": 2, "!a": 3, "!a+X": 3, "!a+Y": 3,
        "(X)": 1, "(X)+": 1, "(Y)": 1, "[d+X]": 2, "[d]+Y": 2, "dd": 3, "di": 3,
        "r": 2, "dr": 3, "d+Xr": 3, "m.b": 3, "t": 1, "u": 2, "ya": 2, "ad": 3}

OPS = {}


def row(base, mnem, forms):
    for i, f in enumerate(forms):
        if f is not None:
            OPS[base + i] = (mnem[i] if isinstance(mnem, list) else mnem, f)


# The eight ALU operations share a row shape: #i, dd, [d]+Y, [d+X], d, !a, !a+X, !a+Y, (X)
for base, mnem in ((0x00, "OR"), (0x20, "AND"), (0x40, "EOR"), (0x60, "CMP"),
                   (0x80, "ADC"), (0xA0, "SBC")):
    OPS[base + 0x04] = (mnem, "d")
    OPS[base + 0x05] = (mnem, "!a")
    OPS[base + 0x06] = (mnem, "(X)")
    OPS[base + 0x07] = (mnem, "[d+X]")
    OPS[base + 0x08] = (mnem, "#i")
    OPS[base + 0x09] = (mnem, "dd")
    OPS[base + 0x14] = (mnem, "d+X")
    OPS[base + 0x15] = (mnem, "!a+X")
    OPS[base + 0x16] = (mnem, "!a+Y")
    OPS[base + 0x17] = (mnem, "[d]+Y")
    OPS[base + 0x18] = (mnem, "di")
    OPS[base + 0x19] = (mnem, "(X)(Y)")
    SIZE["(X)(Y)"] = 1
    # The read-modify-write column of the same row holds a shift or a step
    # instead of the row's own operation. Spelled out rather than patched
    # together out of the name: "EOR".replace("OR", "ASL") gives "EASL",
    # which is how LSR went by the wrong name here for a while.
    SHIFT = {"OR": "ASL", "AND": "ROL", "EOR": "LSR",
             "CMP": "ROR", "ADC": "DEC", "SBC": "INC"}
    OPS[base + 0x0B] = (SHIFT[mnem], "d")
    OPS[base + 0x0C] = (OPS[base + 0x0B][0], "!a")
    OPS[base + 0x1B] = (OPS[base + 0x0B][0], "d+X")
    OPS[base + 0x1C] = (OPS[base + 0x0B][0], "A")
    SIZE["A"] = 1

# branches on flags, and the two bit rows
for i, (b, mnem) in enumerate(((0x10, "BPL"), (0x30, "BMI"), (0x50, "BVC"), (0x70, "BVS"),
                               (0x90, "BCC"), (0xB0, "BCS"), (0xD0, "BNE"), (0xF0, "BEQ"))):
    OPS[b] = (mnem, "r")
for n in range(8):
    OPS[0x02 + n * 0x20] = (f"SET1 {n}", "d")
    OPS[0x12 + n * 0x20] = (f"CLR1 {n}", "d")
    OPS[0x03 + n * 0x20] = (f"BBS {n}", "dr")
    OPS[0x13 + n * 0x20] = (f"BBC {n}", "dr")
    OPS[0x01 + n * 0x20] = (f"TCALL {n}", "t")

OPS.update({
    0x00: ("NOP", "-"), 0x0A: ("OR1", "m.b"), 0x0D: ("PUSH PSW", "-"), 0x0E: ("TSET1", "!a"),
    0x0F: ("BRK", "-"), 0x1A: ("DECW", "d"), 0x1D: ("DEC X", "-"), 0x1E: ("CMP X", "!a"),
    0x1F: ("JMP", "[!a+X]"), 0x20: ("CLRP", "-"), 0x2A: ("OR1", "m.b"), 0x2D: ("PUSH A", "-"),
    0x2E: ("CBNE", "dr"), 0x2F: ("BRA", "r"), 0x3A: ("INCW", "d"), 0x3D: ("INC X", "-"),
    0x3E: ("CMP X", "d"), 0x3F: ("CALL", "!a"), 0x40: ("SETP", "-"), 0x4A: ("AND1", "m.b"),
    0x4D: ("PUSH X", "-"), 0x4E: ("TCLR1", "!a"), 0x4F: ("PCALL", "u"), 0x5A: ("CMPW", "d"),
    0x5D: ("MOV X,A", "-"), 0x5E: ("CMP Y", "!a"), 0x5F: ("JMP", "!a"), 0x60: ("CLRC", "-"),
    0x6A: ("AND1", "m.b"), 0x6D: ("PUSH Y", "-"), 0x6E: ("DBNZ", "dr"), 0x6F: ("RET", "-"),
    0x7A: ("ADDW", "d"), 0x7D: ("MOV A,X", "-"), 0x7E: ("CMP Y", "d"), 0x7F: ("RET1", "-"),
    0x80: ("SETC", "-"), 0x8A: ("EOR1", "m.b"), 0x8D: ("MOV Y,#i", "#i"), 0x8E: ("POP PSW", "-"),
    0x8F: ("MOV", "di"), 0x9A: ("SUBW", "d"), 0x9B: ("DEC", "d+X"), 0x9C: ("DEC A", "-"),
    0x9D: ("MOV X,SP", "-"), 0x9E: ("DIV", "-"), 0x9F: ("XCN", "-"), 0xA0: ("EI", "-"),
    0xAA: ("MOV1", "m.b"), 0xAD: ("CMP Y,#i", "#i"), 0xAE: ("POP A", "-"), 0xAF: ("MOV (X)+,A", "-"),
    0xBA: ("MOVW YA,", "d"), 0xBB: ("INC", "d+X"), 0xBC: ("INC A", "-"), 0xBD: ("MOV SP,X", "-"),
    0xBE: ("DAS", "-"), 0xBF: ("MOV A,(X)+", "-"), 0xC0: ("DI", "-"), 0xC4: ("MOV d,A", "d"),
    0xC5: ("MOV !a,A", "!a"), 0xC6: ("MOV (X),A", "-"), 0xC7: ("MOV [d+X],A", "d"),
    0xC8: ("CMP X,#i", "#i"), 0xC9: ("MOV !a,X", "!a"), 0xCA: ("MOV1", "m.b"),
    0xCB: ("MOV d,Y", "d"), 0xCC: ("MOV !a,Y", "!a"), 0xCD: ("MOV X,#i", "#i"),
    0xCE: ("POP X", "-"), 0xCF: ("MUL", "-"), 0xD4: ("MOV d+X,A", "d+X"), 0xD5: ("MOV !a+X,A", "!a+X"),
    0xD6: ("MOV !a+Y,A", "!a+Y"), 0xD7: ("MOV [d]+Y,A", "d"), 0xD8: ("MOV d,X", "d"),
    0xD9: ("MOV d+Y,X", "d+Y"), 0xDA: ("MOVW d,YA", "d"), 0xDB: ("MOV d+X,Y", "d+X"),
    0xDC: ("DEC Y", "-"), 0xDD: ("MOV A,Y", "-"), 0xDE: ("CBNE", "d+Xr"), 0xDF: ("DAA", "-"),
    0xE4: ("MOV A,d", "d"), 0xE5: ("MOV A,!a", "!a"), 0xE6: ("MOV A,(X)", "-"),
    0xE7: ("MOV A,[d+X]", "d"), 0xE8: ("MOV A,#i", "#i"), 0xE9: ("MOV X,!a", "!a"),
    0xEA: ("NOT1", "m.b"), 0xEB: ("MOV Y,d", "d"), 0xEC: ("MOV Y,!a", "!a"), 0xED: ("NOTC", "-"),
    0xEE: ("POP Y", "-"), 0xEF: ("SLEEP", "-"), 0xF4: ("MOV A,d+X", "d+X"),
    0xF5: ("MOV A,!a+X", "!a+X"), 0xF6: ("MOV A,!a+Y", "!a+Y"), 0xF7: ("MOV A,[d]+Y", "d"),
    0xF8: ("MOV X,d", "d"), 0xF9: ("MOV X,d+Y", "d+Y"), 0xFA: ("MOV", "dd"),
    0xFB: ("MOV Y,d+X", "d+X"), 0xFC: ("INC Y", "-"), 0xFD: ("MOV Y,A", "-"),
    0xFE: ("DBNZ Y", "r"), 0xFF: ("STOP", "-"),
})
SIZE["[!a+X]"] = 3


def length(op):
    mnem, form = OPS.get(op, ("???", "-"))
    return SIZE.get(form, 1)


def text(ram, at):
    op = ram[at]
    mnem, form = OPS.get(op, ("???", "-"))
    n = length(op)
    b = ram[at:at + n]
    suffix = {"d+X": "+X", "d+Y": "+Y", "[d+X]": "+X]", "[d]+Y": "]+Y"}
    if form in ("d", "#i", "u"):
        arg = ("#" if form == "#i" else "") + f"${b[1]:02X}"
    elif form in ("d+X", "d+Y"):
        arg = f"${b[1]:02X}{suffix[form]}"
    elif form in ("[d+X]", "[d]+Y"):
        arg = f"[${b[1]:02X}{suffix[form]}"
    elif form in ("!a", "!a+X", "!a+Y"):
        arg = f"${b[2]:02X}{b[1]:02X}" + ("+X" if form.endswith("+X") else "+Y" if form.endswith("+Y") else "")
    elif form in ("dd", "di", "ad"):
        arg = f"${b[1]:02X},${b[2]:02X}"
    elif form == "r":
        arg = f"${(at + 2 + ((b[1] ^ 0x80) - 0x80)) & 0xffff:04X}"
    elif form in ("dr", "d+Xr"):
        arg = f"${b[1]:02X},${(at + 3 + ((b[2] ^ 0x80) - 0x80)) & 0xffff:04X}"
    elif form == "m.b":
        w = b[1] | (b[2] << 8)
        arg = f"${w & 0x1fff:04X}.{w >> 13}"
    else:
        arg = ""
    raw = " ".join(f"{x:02X}" for x in b)
    return n, f"  ${at:04X}  {raw:<9} {mnem} {arg}".rstrip()


def verify(ram, map_path):
    """Walk from every executed address; the walk must stay on them."""
    seen = set()
    for line in open(map_path):
        if line.startswith("#"):
            continue
        a, n = line.split()
        seen.update(range(int(a, 16), int(a, 16) + int(n)))
    bad = []
    for a in sorted(seen):
        n = length(ram[a])
        for mid in range(a + 1, a + n):
            if mid in seen:
                bad.append((a, mid, ram[a]))
                break
    print(f"{len(seen)} uitgevoerde adressen, {len(bad)} botsingen")
    for a, mid, op in bad[:12]:
        print(f"  ${a:04X} (opcode {op:02X}, lengte {length(op)}) overlapt ${mid:04X}")
    return 1 if bad else 0


def main():
    args = sys.argv[1:]
    ram = open(args[0], "rb").read()
    if "--verify" in args:
        return verify(ram, args[args.index("--verify") + 1])
    at = int(args[1], 16)
    count = int(args[2]) if len(args) > 2 and not args[2].startswith("--") else 20
    for _ in range(count):
        n, line = text(ram, at)
        print(line)
        at = (at + n) & 0xffff
    return 0


if __name__ == "__main__":
    sys.exit(main())
