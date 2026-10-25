# Разбор crash.dmp без отладчика (%LOCALAPPDATA%\TahoeShell\crash.dmp — пишет watchdog): исключение, место сбоя и адреса
# возврата на стеке упавшего потока -> функции и строки (dbghelp из Windows + PDB той же сборки).
#   tools\crash\dumpstack.ps1 <crash.dmp> <TahoeShell.exe той же сборки, рядом .pdb> [сколько слов стека, по умолчанию 4096]
# PDB упавшей сборки обычно уже перезаписан. Какая версия работала — по первой строке log-crash.txt (время запуска) и
# git log; собрать её отдельно: git archive <коммит> | tar -x -C <папка>, затем <папка>\build.ps1. Размер образа (module …
# size) у пересобранной и упавшей должен совпасть — тогда совпадают и адреса. Адреса со стека — кандидаты (сканирование
# памяти стека, а не раскрутка): данные, похожие на адрес возврата, тоже попадут в список.
param([Parameter(Mandatory)][string]$Dump, [Parameter(Mandatory)][string]$Exe, [int]$Words = 4096)
if (-not ('DumpStack1' -as [type])) {
Add-Type -TypeDefinition @'
using System;
using System.IO;
using System.Text;
using System.Collections.Generic;
using System.Runtime.InteropServices;
public static class DumpStack1 {
    [DllImport("dbghelp.dll", SetLastError = true)] static extern uint SymSetOptions(uint o);
    [DllImport("dbghelp.dll", SetLastError = true, CharSet = CharSet.Unicode)] static extern bool SymInitializeW(IntPtr h, string path, bool invade);
    [DllImport("dbghelp.dll", SetLastError = true, CharSet = CharSet.Unicode)] static extern ulong SymLoadModuleExW(IntPtr h, IntPtr file, string image, string module, ulong baseOfDll, uint size, IntPtr data, uint flags);
    [DllImport("dbghelp.dll", SetLastError = true, CharSet = CharSet.Unicode)] static extern bool SymFromAddrW(IntPtr h, ulong addr, out ulong disp, IntPtr symbol);
    [DllImport("dbghelp.dll", SetLastError = true, CharSet = CharSet.Unicode)] static extern bool SymGetLineFromAddrW64(IntPtr h, ulong addr, out uint disp, ref LINE line);
    [DllImport("dbghelp.dll", SetLastError = true)] static extern bool SymCleanup(IntPtr h);
    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    public struct LINE { public uint SizeOfStruct; public IntPtr Key; public uint LineNumber; public IntPtr FileName; public ulong Address; }

    static uint U32(byte[] b, long o) { return BitConverter.ToUInt32(b, (int)o); }
    static ulong U64(byte[] b, long o) { return BitConverter.ToUInt64(b, (int)o); }

    static string Sym(IntPtr h, ulong a) {
        int size = 88 + 2 * 512;
        IntPtr p = Marshal.AllocHGlobal(size);
        try {
            for (int i = 0; i < size; ++i) Marshal.WriteByte(p, i, 0);
            Marshal.WriteInt32(p, 0, 88);          // SizeOfStruct
            Marshal.WriteInt32(p, 80, 511);        // MaxNameLen
            ulong disp;
            string s = "?";
            if (SymFromAddrW(h, a, out disp, p)) {
                int len = Marshal.ReadInt32(p, 76); // NameLen
                s = Marshal.PtrToStringUni(new IntPtr(p.ToInt64() + 84), len) + "+0x" + disp.ToString("x");
            }
            LINE line = new LINE();
            line.SizeOfStruct = (uint)Marshal.SizeOf(typeof(LINE));
            uint d32;
            if (SymGetLineFromAddrW64(h, a, out d32, ref line))
                s += "  (" + Path.GetFileName(Marshal.PtrToStringUni(line.FileName)) + ":" + line.LineNumber + ")";
            return s;
        } finally { Marshal.FreeHGlobal(p); }
    }

    public static string Run(string dump, string exe, int words) {
        var sb = new StringBuilder();
        byte[] b = File.ReadAllBytes(dump);
        if (U32(b, 0) != 0x504D444D) return "not a minidump";
        uint n = U32(b, 8), dir = U32(b, 12);
        long exc = -1, threads = -1, modules = -1;
        for (uint i = 0; i < n; ++i) {
            long e = dir + i * 12;
            uint type = U32(b, e), rva = U32(b, e + 8);
            if (type == 6) exc = rva; else if (type == 3) threads = rva; else if (type == 4) modules = rva;
        }
        if (exc < 0) return "no exception stream";
        uint tid = U32(b, exc);
        uint code = U32(b, exc + 8);
        ulong addr = U64(b, exc + 8 + 16);
        uint np = U32(b, exc + 8 + 24);
        ulong p0 = U64(b, exc + 8 + 32), p1 = U64(b, exc + 8 + 40);
        uint ctxRva = U32(b, exc + 8 + 152 + 4);
        ulong rip = U64(b, ctxRva + 0xF8), rsp = U64(b, ctxRva + 0x98);
        sb.AppendFormat("exception 0x{0:x8} at 0x{1:x} thread {2}; params {3}: 0x{4:x} 0x{5:x}; rip 0x{6:x} rsp 0x{7:x}\n", code, addr, tid, np, p0, p1, rip, rsp);
        // Модуль TahoeShell.exe
        ulong mbase = 0; uint msize = 0;
        uint mcount = U32(b, modules);
        for (uint i = 0; i < mcount; ++i) {
            long m = modules + 4 + i * 108;
            ulong baseOf = U64(b, m); uint sz = U32(b, m + 8); uint nameRva = U32(b, m + 20);
            uint nlen = U32(b, nameRva);
            string name = Encoding.Unicode.GetString(b, (int)nameRva + 4, (int)nlen);
            if (name.EndsWith("TahoeShell.exe", StringComparison.OrdinalIgnoreCase)) { mbase = baseOf; msize = sz; sb.AppendFormat("module {0} base 0x{1:x} size 0x{2:x} timestamp 0x{3:x}\n", name, baseOf, sz, U32(b, m + 16)); }
        }
        // Стек потока
        uint tcount = U32(b, threads);
        long stackRva = -1; ulong stackStart = 0; uint stackSize = 0;
        for (uint i = 0; i < tcount; ++i) {
            long t = threads + 4 + i * 48;
            if (U32(b, t) != tid) continue;
            stackStart = U64(b, t + 24); stackSize = U32(b, t + 32); stackRva = U32(b, t + 36);
        }
        IntPtr h = new IntPtr(0x7A0E);
        SymSetOptions(0x2 | 0x10 | 0x4); // UNDNAME | LOAD_LINES | DEFERRED_LOADS
        if (!SymInitializeW(h, Path.GetDirectoryName(exe), false)) return sb + "SymInitialize failed";
        ulong loaded = SymLoadModuleExW(h, IntPtr.Zero, exe, null, mbase, msize, IntPtr.Zero, 0);
        sb.AppendFormat("symbols loaded at 0x{0:x} (err {1})\n", loaded, loaded == 0 ? Marshal.GetLastWin32Error() : 0);
        sb.AppendFormat("FAULT  +0x{0:x}  {1}\n", rip - mbase, Sym(h, rip));
        sb.AppendFormat("stack 0x{0:x} size 0x{1:x} rva 0x{2:x}\n", stackStart, stackSize, stackRva);
        if (stackRva <= 0) {
            // Память стека — в списке областей памяти (MemoryListStream 5 или Memory64ListStream 9)
            for (uint i = 0; i < n; ++i) {
                long e = dir + i * 12;
                uint type = U32(b, e), rva = U32(b, e + 8);
                if (type == 5) {
                    uint cnt = U32(b, rva);
                    for (uint k = 0; k < cnt; ++k) {
                        long d = rva + 4 + k * 16;
                        ulong start = U64(b, d); uint size = U32(b, d + 8), drva = U32(b, d + 12);
                        if (rsp >= start && rsp < start + size) { stackStart = start; stackSize = size; stackRva = drva; }
                    }
                } else if (type == 9) {
                    ulong cnt = U64(b, rva), baseRva = U64(b, rva + 8), pos = baseRva;
                    for (ulong k = 0; k < cnt; ++k) {
                        long d = rva + 16 + (long)k * 16;
                        ulong start = U64(b, d), size = U64(b, d + 8);
                        if (rsp >= start && rsp < start + size) { stackStart = start; stackSize = (uint)size; stackRva = (long)pos; }
                        pos += size;
                    }
                }
            }
            sb.AppendFormat("stack from memory list: 0x{0:x} size 0x{1:x} rva 0x{2:x}\n", stackStart, stackSize, stackRva);
        }
        if (stackRva >= 0 && rsp >= stackStart) {
            long off = (long)(rsp - stackStart);
            int count = 0;
            for (long o = off; o + 8 <= stackSize && count < words; o += 8, ++count) {
                ulong v = U64(b, stackRva + o);
                if (v >= mbase && v < mbase + msize) sb.AppendFormat("  [rsp+0x{0:x}] +0x{1:x}  {2}\n", o - off, v - mbase, Sym(h, v));
            }
        } else sb.Append("stack not found\n");
        SymCleanup(h);
        return sb.ToString();
    }
}
'@
}
[DumpStack1]::Run($Dump, $Exe, $Words)
