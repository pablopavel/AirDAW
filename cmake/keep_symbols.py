"""Files a Windows build's AirDAW.pdb under dist/symbols/<build>/ (not in git), so crash reports from that build can be
decoded later with decode_crash.py. Run it whenever an AirDAW.exe is handed out (e.g. when dist/AirDAW-win64.zip is
refreshed).

    python cmake/keep_symbols.py build/AirDAW_artefacts/Release/AirDAW.exe
"""
import os
import shutil
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))


def build_id(exe):
    """The GUID + age of the .pdb the exe was linked with (its CodeView record), as crash reports print it."""
    d = open(exe, "rb").read()
    pe = struct.unpack_from("<I", d, 0x3C)[0]
    nsec = struct.unpack_from("<H", d, pe + 6)[0]
    opt = pe + 24
    magic = struct.unpack_from("<H", d, opt)[0]
    dirs = opt + (112 if magic == 0x20B else 96)
    dbg_rva, dbg_size = struct.unpack_from("<II", d, dirs + 6 * 8)
    sec = opt + struct.unpack_from("<H", d, pe + 20)[0]
    def rva_to_off(rva):
        for i in range(nsec):
            vsz, va, raw_sz, raw = struct.unpack_from("<IIII", d, sec + i * 40 + 8)
            if va <= rva < va + max(vsz, raw_sz):
                return rva - va + raw
        return None
    off = rva_to_off(dbg_rva)
    for i in range(dbg_size // 28):
        typ, size, rva, ptr = struct.unpack_from("<IIII", d, off + i * 28 + 12)
        if typ == 2 and d[ptr:ptr + 4] == b"RSDS":
            d1, d2, d3 = struct.unpack_from("<IHH", d, ptr + 4)
            d4 = d[ptr + 12:ptr + 20]
            age = struct.unpack_from("<I", d, ptr + 20)[0]
            return "%08X%04X%04X%s%X" % (d1, d2, d3, d4.hex().upper(), age)
    return None


def main():
    exe = sys.argv[1] if len(sys.argv) > 1 else os.path.join(HERE, "..", "build", "AirDAW_artefacts", "Release", "AirDAW.exe")
    pdb = os.path.splitext(exe)[0] + ".pdb"
    bid = build_id(exe)
    if not bid or not os.path.exists(pdb):
        print("no build id or no .pdb next to", exe); return 1
    dst = os.path.join(HERE, "..", "dist", "symbols", bid)
    os.makedirs(dst, exist_ok=True)
    shutil.copy2(pdb, os.path.join(dst, "AirDAW.pdb"))
    print("symbols kept:", os.path.normpath(os.path.join(dst, "AirDAW.pdb")))
    return 0


if __name__ == "__main__":
    sys.exit(main())
