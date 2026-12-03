"""Turns the "AirDAW.exe+0x..." lines of a crash report into function names and source lines (Windows).

    python cmake/decode_crash.py AirDAW-error-log.txt           (the file a user sent; decodes its last crash report)

Needs the .pdb of exactly the build that crashed: the report's "Build:" line names it, and keep_symbols.py files each
build's .pdb under dist/symbols/<build>/AirDAW.pdb when the Windows zip is made.
"""
import ctypes
import ctypes.wintypes as wt
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
SYMBOLS = os.path.join(HERE, "..", "dist", "symbols")


class SYMBOL_INFOW(ctypes.Structure):
    _fields_ = [("SizeOfStruct", wt.ULONG), ("TypeIndex", wt.ULONG), ("Reserved", ctypes.c_uint64 * 2), ("Index", wt.ULONG),
                ("Size", wt.ULONG), ("ModBase", ctypes.c_uint64), ("Flags", wt.ULONG), ("Value", ctypes.c_uint64),
                ("Address", ctypes.c_uint64), ("Register", wt.ULONG), ("Scope", wt.ULONG), ("Tag", wt.ULONG),
                ("NameLen", wt.ULONG), ("MaxNameLen", wt.ULONG), ("Name", wt.WCHAR * 1024)]


class IMAGEHLP_LINEW64(ctypes.Structure):
    _fields_ = [("SizeOfStruct", wt.DWORD), ("Key", ctypes.c_void_p), ("LineNumber", wt.DWORD),
                ("FileName", wt.LPWSTR), ("Address", ctypes.c_uint64)]


def main():
    if len(sys.argv) < 2:
        print(__doc__); return 1
    text = open(sys.argv[1], encoding="utf-8", errors="replace").read()
    start = text.rfind("========== CRASH ==========")
    if start < 0:
        print("no crash report in", sys.argv[1]); return 1
    report = text[start:]
    end = report.find("========== end of crash report ==========")
    report = report[:end + 41] if end >= 0 else report
    m = re.search(r"Build: ([0-9A-F]+)", report)
    pdb = os.path.join(SYMBOLS, m.group(1), "AirDAW.pdb") if m else ""
    if not m or not os.path.exists(pdb):
        print(report)
        print("\n(no symbols for this build%s: expected %s)" % ("" if m else " - the report has no Build line", pdb or "dist/symbols/<build>/AirDAW.pdb"))
        return 1

    dbg = ctypes.WinDLL("dbghelp.dll")
    proc = ctypes.c_void_p(0x1234)  # any unique value: no real process is needed to read a .pdb
    dbg.SymSetOptions(0x00000002 | 0x00000010)  # undecorated names, line numbers
    if not dbg.SymInitializeW(proc, None, False):
        print("SymInitialize failed"); return 1
    base = 0x140000000
    dbg.SymLoadModuleExW.restype = ctypes.c_uint64
    dbg.SymLoadModuleExW.argtypes = [ctypes.c_void_p, ctypes.c_void_p, wt.LPCWSTR, wt.LPCWSTR, ctypes.c_uint64, wt.DWORD, ctypes.c_void_p, wt.DWORD]
    if not dbg.SymLoadModuleExW(proc, None, pdb, None, base, 0x10000000, None, 0):
        print("could not load", pdb); return 1
    dbg.SymFromAddrW.argtypes = [ctypes.c_void_p, ctypes.c_uint64, ctypes.POINTER(ctypes.c_uint64), ctypes.POINTER(SYMBOL_INFOW)]
    dbg.SymGetLineFromAddrW64.argtypes = [ctypes.c_void_p, ctypes.c_uint64, ctypes.POINTER(wt.DWORD), ctypes.POINTER(IMAGEHLP_LINEW64)]

    def name(off):
        addr = base + off
        s = SYMBOL_INFOW(); s.SizeOfStruct = 88; s.MaxNameLen = 1024  # sizeof(SYMBOL_INFOW) with its one-character name
        disp = ctypes.c_uint64(0)
        out = s.Name if dbg.SymFromAddrW(proc, addr, ctypes.byref(disp), ctypes.byref(s)) else "?"
        ln = IMAGEHLP_LINEW64(); ln.SizeOfStruct = ctypes.sizeof(IMAGEHLP_LINEW64); d2 = wt.DWORD(0)
        if dbg.SymGetLineFromAddrW64(proc, addr, ctypes.byref(d2), ctypes.byref(ln)):
            out += "   (%s:%d)" % (os.path.relpath(ln.FileName, os.path.join(HERE, "..")) if ln.FileName.lower().startswith(os.path.abspath(os.path.join(HERE, "..")).lower()) else os.path.basename(ln.FileName), ln.LineNumber)
        return out

    print(re.sub(r"AirDAW\.exe\+0x([0-9a-f]+)", lambda mm: mm.group(0) + "  " + name(int(mm.group(1), 16)), report))
    return 0


if __name__ == "__main__":
    sys.exit(main())
