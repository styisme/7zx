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
Layout and menus follow the 7-Zip File Manager:

  File      Open (Ctrl+O, or drop an archive on the window), Close, Exit
  Edit      Select all / none / invert, Delete (Del), Password, Info
  View      Refresh (F5), Sort by name / size / time
  Bookmarks Add (Ctrl+B) / Clear, up to 8 entries, kept in the registry
  Tools     Options (System / 7-Zip / Folders / Editor / Settings / Language)
  Help      Install or remove the Explorer menu, About 7zx
  Toolbar   Add / Extract / Test / Copy / Move / Delete / Info
  Archive:  address combo with history and a "..." browse button
  List      Name / Size / Packed / Modified / Attributes, ".." goes up,
            double-click a folder to enter it, double-click a file to extract
            it to %TEMP%\7zx and hand it to the registered application
  Status    "Ready | N objects" with a GDI drawn progress bar and Cancel

  LANGUAGE  The interface ships in English and Simplified Chinese.
            Tools -> Options -> Language: Auto / Chinese / English.
            The Chinese UI needs the system ANSI code page to be 936, that is
            a Chinese edition of Windows; on other systems the English UI is
            used automatically.  In Chinese mode the menu bar and message
            boxes also switch to SimSun so nothing renders as empty boxes.

  The window uses only user32 / gdi32 / comdlg32 / shell32 / advapi32 and the
  built-in window classes.  The list control is loaded at run time from
  comctl32 (SysListView32); when comctl32 is missing the program falls back to
  a plain list box, so Windows 95 without IE 3 still works.

READ ONLY FORMATS
-----------------
  The command line and the GUI open these in addition to 7z:
  zip (stored/deflate/zip64), tar, gz/tgz, bz2/tbz/tbz2, xz/txz, lzma,
  ISO 9660 (Joliet), .001 volumes (stitched, inner format sniffed), z, cpio.
  l / t / x / e work on all of them; a / u / d / rn write 7z only.

  Not supported on purpose: RAR (the unRAR licence forbids reusing its code in
  another extractor and RAR5 is unpublished), Zstandard, CAB-LZX.
  Please open those with 7-Zip itself.

