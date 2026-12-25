7zx -- 7-Zip engine port for Windows 95 .. Windows 11
=====================================================

7zx.exe    single-file 7z command line archiver, no dependencies.
7zxui.exe  the same engine behind a native window (Win95 .. 11).
It uses the official 7-Zip LZMA SDK (pure C engine, version 26.06) and a
hand written Win32 layer: no CRT, no OCX, no DLL to register, no installer.
Just copy the exe and run it.

Runs on: Windows 95 / 98 / ME / NT 4.0 / 2000 / XP / Vista / 7 / 8 / 10 / 11
Best experience: Windows XP (and any later NT based system).


GRAPHICAL VERSION (7zxui.exe)
-----------------------------
  Open...      pick a .7z archive (you can also drop one on the window)
  Extract      unpack next to the archive, or pick a folder in the dialog
  Add...       pick a folder and compress it into the current archive
  Test         verify CRCs
  Archive -> Delete selected     remove the highlighted entry
  Password:    used by Extract / Test (AES-256, -mhe headers included)
  Cancel       stops a running job; files already written are kept
  The log pane shows the same text the console version prints.

  The window has a folder tree on the left and the entry list on the right:
  pick a folder in the tree and only that folder is listed.
  The window uses only user32 / gdi32 / comdlg32 / shell32 and the built-in
  window classes, so it does not need comctl32 and does not care which
  version of Internet Explorer is installed.  The tree control is loaded at
  run time; if comctl32 is missing the program falls back to a plain list.
  The progress bar is drawn by the program itself.  All UI text is plain
  ASCII.


EXPLORER RIGHT CLICK MENU (7zxshellext.dll)
-------------------------------------------
  Install it once:        7zx reg
  Remove it again:        7zx unreg
  (In the GUI: Help -> Install Explorer menu / Remove Explorer menu)

  After that, right clicking in Explorer gives you:
    .7z file        "Extract with 7zx here"
                    "Extract to "<name>\""
    folder / file   "Add to "<name>.7z""

  The extension only starts 7zx.exe, so a long job never freezes Explorer.
  7zxshellext.dll must stay in the same folder as 7zx.exe; if you move the
  folder, run "7zx reg" again.  If another 7-Zip is installed you will see
  two 7z entries in the menu, which is normal.


USAGE
-----
  7zx a out.7z data                 create archive from file or folder
  7zx a -mx=9 out.7z data           max compression (0..9, default 5)
  7zx a -md=16m out.7z data         set LZMA dictionary size
  7zx a -ms=off out.7z data         do not use solid blocks
  7zx a out.7z *.txt                wildcards are expanded by 7zx itself
  7zx a prog.7z prog -m0=BCJ -m1=LZMA2:d=16m
                                     explicit filter chain (BCJ ARM ARMT PPC
                                     SPARC IA64 ARM64 RISCV Delta Copy LZMA LZMA2)
  7zx u out.7z data                 update: add new files, refresh changed
  7zx d out.7z "data\tmp\*"          delete matching entries
  7zx rn out.7z a.txt b.txt         rename an entry
  7zx l out.7z                      list contents (Method / Solid / Blocks)
  7zx l out.7z -slt                 machine readable listing
  7zx t out.7z                      verify CRCs
  7zx x out.7z -oD:\dst             extract with full paths
  7zx e out.7z -oD:\dst             extract flat (no paths)
  7zx x out.7z -y                   overwrite without asking
  7zx x out.7z -so > dump.bin       write extracted data to stdout
  7zx x enc.7z -pSECRET -oD:\dst    extract an AES-256 archive (-mhe too)
  7zx a out.7z data -x"!*.tmp"      exclude a mask   (-i"!*.txt" = only these)
  7zx a out.7z @list.txt            read file names from a list file
  7zx -version                      show version and build number

Switches: -mx=n -md=size -mfb=n -mc=n -ms[=on|off] -m0=.. -m1=..
          -o=dir -y -r -x"!mask" -i"!mask" -sdel -so -slt -bb[0-3] -t7z
          -p is for reading encrypted archives only (see LIMITS)

DEFAULT METHOD
--------------
  The compressor is LZMA2 with a 1 MB dictionary at -mx=5, exactly what
  7-Zip 26 picks for .7z.  Files ending in .exe / .dll / .sys get the BCJ
  (x86 branch) filter automatically, like 7-Zip does.


DEFAULTS BY LEVEL
-----------------
  -mx=0..3   dictionary  64 KB     (good for machines with little RAM)
  -mx=4      dictionary 512 KB
  -mx=5      dictionary   1 MB     (default)
  -mx=6      dictionary   4 MB
  -mx=7      dictionary   8 MB
  -mx=8      dictionary  16 MB
  -mx=9      dictionary  32 MB


LIMITS (by design, not bugs)
----------------------------
  - AES-256 works both ways since 1.6.0.  "7zx x enc.7z -pSECRET" reads
    LZMA/LZMA2/Copy/BCJ/Delta archives and -mhe=on headers; "7zx a -pSECRET"
    creates a 7zAES archive, optionally with -mhc=on / -mhe=on.
    A wrong password shows "CRC Failed" plus a note that the password is
    probably wrong.  An encrypted folder is decrypted in one piece, so peak
    memory is about the packed size of that folder plus the unpack buffer.
  - BCJ2 is supported both ways: "-m0=BCJ2 [-m1=LZMA2]" creates one, and
    archives written by 7-Zip with either BCJ2 folder layout are extracted.
  - PPMd compresses and decompresses: "7zx a -m0=PPMd [-mo=6] file.7z dir".
  - -mhc=on compresses the header (it becomes a coded stream after the data),
    -mhe=on encrypts it, -si[name] archives stdin, "-v10m" splits the archive
    into name.7z.001/002/..., and "a -sfx out.exe" builds a self extracting
    archive (7zxsfs.exe must sit next to 7zx.exe; the stub finds the payload
    by validating the 7z start header CRC, so no fixed offset is assumed).
  - "-mmt=N" uses the LZMA/LZMA2 thread pool; on Windows 95/98/ME it falls
    back to one thread automatically and says so, because the SDK thread
    layer needs CreateEventW/CreateSemaphoreW, which 9x only stubs.
  - PPMd encoding is always single threaded.
  - Long paths: NT systems (2000..11) switch to the \\?\ form above 248
    characters, up to 32767.  Windows 95/98/ME does not know that prefix, so
    there the limit stays 260 characters.  Buffers are 1024 bytes.
  - The entry list is multi-select (Shift/Ctrl).  "Extract" unpacks only the
    selected entries, "Delete" removes them all, and dragging a selection out
    drops real files into Explorer (CF_HDROP, see src/ui/dragout.c).
  - File names are handled in the ANSI code page, like every Windows 95 era
    tool.  Chinese names need a Chinese Windows code page.


COMPATIBILITY NOTES
-------------------
The exe imports 30 functions, all from KERNEL32.DLL, and every one of them
exists on Windows 95.  It imports nothing from MSVCRT.DLL, which is the usual
reason modern binaries cannot start on 95/98/ME.  It is a 32 bit i386 PE with
subsystem version 4.00 (7zxui.exe: subsystem 4.00, Windows GUI, plus
USER32/GDI32/COMDLG32/SHELL32 - all shipped with Windows 95; 7zxshellext.dll:
KERNEL32/USER32/SHELL32/ADVAPI32).  comctl32 is never imported statically.

You can check the imports yourself:
    dumpbin /imports 7zx.exe
    objdump -p 7zx.exe  | find "DLL Name"
    objdump -p 7zxui.exe | find "DLL Name"
    objdump -p 7zxshellext.dll | find "DLL Name"


LICENSE
-------
MIT (see LICENSE.txt).  The LZMA SDK inside is public domain, by Igor Pavlov.
7-Zip is a trademark of Igor Pavlov; this tool is format compatible only.
