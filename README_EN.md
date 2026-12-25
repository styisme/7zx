[简体中文](README.md) | **English**

# 7zx

> A native Win32 port of the 7-Zip engine. **Four files, one 220 KB EXE, Windows 95 through Windows 11** — no .NET, no VC++ runtime, no CRT. The codec core is 7-Zip's official LZMA SDK 26.06 pure C engine; the 7z container layer and the classic Win32 UI are written from scratch.

[![Build win32](https://github.com/styisme/7zx/actions/workflows/build.yml/badge.svg)](https://github.com/styisme/7zx/actions/workflows/build.yml)
[![Version](https://img.shields.io/badge/version-1.8.0-512BD4)]()
[![License: MIT](https://img.shields.io/badge/License-MIT-yellow.svg)](LICENSE)
[![Made with AI](https://img.shields.io/badge/made%20with-AI-FF6B6B)](docs/AI_DISCLOSURE.md)
[![Platform](https://img.shields.io/badge/platform-Windows%2095%20~%2011-brightgreen)]()

---

## ⚠️ AI disclosure

> **Large language models were used extensively during development. A human owns the requirements, on-device testing, review and releases.**
>
> Scope and known risks: [docs/AI_DISCLOSURE.md](docs/AI_DISCLOSURE.md). This project follows the [AI development guidelines](https://github.com/styisme/ai-development-guidelines).

---

## 📦 Version and provenance

Current release: **v1.8.0** (`versionCode 10800`). The single source of truth is [CHANGELOG.md](CHANGELOG.md) plus the `VERSION` file; `build/version_gen.py` injects it into the sources, the PE resource, the window title and `-version` output.

**Based on 7-Zip 26.06.** The decompression/compression core is the official LZMA SDK 26.06 C source, vendored as-is under `third_party/lzma-sdk/C/`. The 7z writer, the extractor, the CLI front end, the GUI, the SFX stub and the shell extension are all original code.

This is an **independent implementation**, not a 7-Zip fork, and no 7-Zip C++ application source (LGPL, Unicode-only, modern CRT) was copied. Compatibility is at the **file format** level only — see [LICENSE-7Zip.md](LICENSE-7Zip.md). Sibling project: [XPSend](https://github.com/styisme/xpsend) (LocalSend protocol on Win32).

---

## ✨ Features

### 🗜️ Format and codecs
- **Full 7z pipeline** — create, append, update, delete, rename, list, test, extract, extract to stdout. `a l t x e u d rn` mirror the official CLI semantics.
- **Codecs** — Copy, LZMA, LZMA2, PPMd, plus BCJ2 (`-m0=BCJ2`, both official folder layouts reproduced field by field).
- **Filter family** — BCJ(x86), ARM, ARMT, PPC, SPARC, IA64, ARM64, **RISCV** (new in 26.06), Delta; chainable with LZMA/LZMA2, auto-selected by extension for `.exe`/`.dll`.
- **Solid or per-file** — solid by default, `-ms=off` for per-file; `-mx=0/1/5/9`, `-md/-mfb/-mc/-mo` all honoured.
- **Every archive we write passes `7zz t`** from the official 26.06 build, byte-for-byte identical after extraction.

### 📂 Read-only containers (the formats 7-Zip opens)
- **zip** (stored, deflate, zip64 central directory), **tar**, **gzip**, **bzip2**, **xz**, **lzma**, **ISO 9660** (Joliet names) and **`.001` volumes** (stitched, then the inner format is sniffed); `.z` / `.cpio` are probed.
- **Two-layer containers** (`.tar.gz` / `.tar.bz2` / `.tar.xz`) unwrap in one pass and produce the directory tree directly.
- All of it uses **in-tree decoders** (`src/fmt/`), no system DLLs. `l` / `t` / `x` / `e` behave like the 7z ones, and the GUI browses, extracts and tests these archives as well.
- Deliberately **not** supported: RAR (the unRAR licence forbids reusing its code in another extractor, and RAR5 is not published), Zstandard, CAB-LZX. The GUI's "7-Zip" options page and the docs both say "open those with 7-Zip itself".

### 🔐 Encryption and headers
- **7zAES both ways** — `a -pPASSWORD` writes AES-256 archives, `x -pPASSWORD` reads official ones. The C SDK lacks this coder, so both directions are hooked into the coder chain here.
- **`-mhe=on`** — encrypted headers: file names are hidden until the password is given.
- **`-mhc=on`** — the header goes out as a separate LZMA stream after the data (`kEncodedHeader`), byte-compatible with the official layout.
- **Wrong password fails loudly** — CRC failure plus an explicit hint, never silent garbage.

### 🧰 CLI and automation
- `a l t x e u d rn` with `-mx -md -mfb -mc -ms -m0/-m1/-m2 -mo -mhc -mhe -mmt -o -y -r -p -v -si -sfx -x! -i! -sdel -so -slt -bb -t7z -w @list`.
- **Volumes** — `-v10m` writes `<name>.001/.002/…`; point extraction at `.001` and cross-volume streams are stitched automatically.
- **stdin** — `type big.bin | 7zx a out.7z -si=big.bin`.
- **SFX** — `a -sfx out.exe …`; the stub locates the appended archive by scanning for the signature and verifying the start header CRC, not by trusting the PE section table.
- **Machine-readable output** — `-slt`, `-so`, `-bb`, and scriptable exit codes.
- One command stamps the version everywhere: `python3 build/version_gen.py --set 1.7.1` (build number auto-increments).

### 🖥️ GUI (`7zxui.exe`)
- **Same interaction model as the 7-Zip File Manager** — menus `File / Edit / View / Bookmarks / Tools / Help`, toolbar `Add / Extract / Test / Copy / Move / Delete / Info`, an `Archive:` combo with `...` browse, five columns (Name / Size / Packed / Modified / Attributes) and a `Ready | N objects` status bar.
- **Chinese and English UI** — `Tools → Options → Language` switches or follows the system; in Chinese mode the menu bar and message boxes also switch to SimSun + charset 134 (`SystemParametersInfo(SPI_SETNONCLIENTMETRICS)`), so menus never render as empty boxes.
- **Sub-folders, `..`, double-click** — a file is extracted to `%TEMP%\7zx` first and then handed to the shell; `Ctrl+O`, `F5`, `Del`, `Ctrl+A`, `Ctrl+B` match 7-Zip.
- **Built-in controls only** — `BUTTON / EDIT / LISTBOX / STATIC`. **No comctl32 dependency**: `SysListView32` is loaded at runtime via `LoadLibraryA("comctl32.dll")` and the list falls back to a plain `LISTBOX` when unavailable, so Windows 95 still works.
- **GDI-drawn status bar** (progress + cancel); already-extracted files are kept on abort.
- **Multi-select and drag-out** — Extract/Delete act on the selection; dragging hands a hand-written `IDataObject` (CF_HDROP) + `IDropSource` to Explorer.
- **Drop an archive on the window** to open it.

### 🧩 Shell integration (`7zxshellext.dll`)
- **Three context-menu entries** — `Extract with 7zx here` and `Extract to "<name>\"` on `.7z` files, `Add to "<name>.7z"` on folders, drives and any file.
- **Hand-written COM in plain C**, no C++ runtime: `IShellExtInit` + `IContextMenu` + `IClassFactory` vtables built by hand.
- **Explorer never blocks** — `InvokeCommand` spawns `7zx.exe` from the same directory; the engine does not live inside the DLL.
- **One switch** — `7zx reg` / `7zx unreg`, also available from the GUI `Help` menu.

### 🕰️ Legacy Windows support (the whole point)
- **Windows 95 OSR1 and newer**: 95 / 98 / ME / NT4 / 2000 / XP / Vista / 7 / 8 / 8.1 / 10 / 11. **XP is the sweet spot**: PE subsystem 4.00, i386 instruction baseline, and the console build imports nothing but `KERNEL32.dll`.
- **No CRT** — `-nostdlib`, only `libgcc` linked statically; custom entry point, own memcpy/heap/argv/console.
- **Win9x fallbacks** — `IsProcessorFeaturePresent` (2000+) is implemented in `src/os/win9x_compat.c`; `-mmt` degrades to single-threaded on 95/98/ME with a one-line notice; the `\\?\` long-path prefix is skipped there.
- **Long paths** — on NT, paths of 248+ chars are converted to `\\?\C:\…` / `\\?\UNC\…` (absolutised and normalised first); buffer raised to 1024, limit 32767.
- Per-API minimum versions and degradation strategy: [docs/COMPATIBILITY.md](docs/COMPATIBILITY.md).

---

## 🖼️ Screenshots

The GUI on a real run (Wine 10, Simplified Chinese selected under `Tools → Options → Language`):

![7zxui.exe, Chinese UI](docs/gui-zh.png)

Double-click a folder to descend, `..` to go back; the columns match 7-Zip (Name / Size / Packed / Modified / Attributes):

![inside a folder](docs/gui-zh-navigate.png)

The options dialog mirrors 7-Zip's pages: `System / 7-Zip / Folders / Editor / Settings / Language`. The 7-Zip page lists the extensions this build opens and names RAR / Zstandard / CAB-LZX as unsupported.

The `Help` menu installs/removes the Explorer context menu — same as `7zx reg` / `7zx unreg`:

![Help menu](docs/gui-shell-menu.png)

---

## 📱 Quick start

1. Grab `7zx-<version>-win32.zip` from [Releases](https://github.com/styisme/7zx/releases) and unzip `7zx.exe`, `7zxui.exe`, `7zxsfs.exe`, `7zxshellext.dll` into **one directory** (the shell extension and the SFX stub look for their siblings).
2. Double-click `7zxui.exe`, or run `7zx.exe` in a console to see the usage text.
3. Create: `7zx a out.7z data\` — extract: `7zx x out.7z -oD:\dst`.
4. Want Explorer integration? `7zx reg` (remove with `7zx unreg`).

```bat
7zx a out.7z data\                              :: create (LZMA2 solid by default)
7zx a -mx=9 -md=16m out.7z data                 :: level + dictionary
7zx a prog.7z prog -m0=BCJ -m1=LZMA2:d=16m      :: explicit filter chain
7zx x enc.7z -pSECRET -oD:\dst                  :: AES-256, including -mhe headers
7zx l out.7z -slt                               :: listing, machine readable
```

Full manual (every switch, every button, version injection, exit codes): **[docs/USER_GUIDE_zh.md](docs/USER_GUIDE_zh.md)** (Chinese).

---

## 🧰 Command line

```
7zx.exe a  <archive> <files...>       create / append (update when it exists)
7zx.exe u  <archive> <files...>       update: add new, replace changed
7zx.exe d  <archive> <masks...>       delete entries
7zx.exe rn <archive> <old> <new>      rename an entry
7zx.exe l  <archive> [-slt]           list
7zx.exe t  <archive>                  verify CRCs
7zx.exe x  <archive> [-odir]          extract with full paths
7zx.exe e  <archive> [-odir]          extract flat
7zx.exe x  <archive> -so > dump.bin   extract to stdout
7zx.exe -version                      version / build / engine
7zx.exe reg | unreg                   install / remove the Explorer menu
```

| Exit code | Meaning |
| --- | --- |
| 0 | success |
| 1 | command-line usage error / unknown switch |
| 2 | operation failed (archive unreadable, nothing to pack, CRC mismatch, write error, wrong password) |

---

## 🛠️ Build and test

Linux (or WSL / MSYS2) with the mingw-w64 i686 cross toolchain:

```bash
sudo apt-get install gcc-mingw-w64-i686 binutils-mingw-w64-i686 zip
make host        # Linux build -> dist/7zx (used by the tests)
make all         # win32 + ui + shell + sfx
make release     # dist/7zx-<version>-win32.zip
make test        # 130 regression tests (91 without REF7Z)

REF7Z=/path/to/official/7zz make test   # cross-check against official 7-Zip
```

Key flags: `-march=i386 -mtune=i386` (386 baseline, no CMOV/SSE),
`-nostdlib -Wl,--entry,_zx_win_entry -Wl,--major-subsystem-version,4 -Wl,--minor-subsystem-version,0`
(no CRT at all; subsystem 4.00 is the highest Win95 accepts), `-DZ7_ST` for the single-threaded codec core.

| Path | Purpose |
| --- | --- |
| `build/version_gen.py` | version injection: `--set X.Y.Z` / `--build N` / `--date` / `--print` |
| `tests/run_tests.sh` | 130 tests (91 without `REF7Z`): create/extract round trips, official cross-checks, volumes, AES, long paths |
| `tests/shellext_probe.cpp` | COM probe for the context menu (`CoCreateInstance` → `QueryContextMenu` → `InvokeCommand`) |
| `.github/workflows/build.yml` | CI: build → test → assert PE headers and import tables |

---

## 🚧 Risks and limitations

1. **Heavy AI involvement** — code, docs and tests are largely AI-assisted; a human validates on real machines. Do not treat this as a security-audited implementation.
2. **Crypto implementation risk** — the 7zAES property parsing, the 2^19-round SHA-256 KDF and AES-256-CBC were implemented from the format spec and official artefacts, and verified both ways against official builds, but **have not been third-party audited**.
3. **High memory peak when decrypting** — each encrypted folder is decrypted in one piece.
4. **Win9x is "built to the constraints, verified in Wine"** — PE headers, import table, no CRT, single thread, i386 baseline are all constructed for 95, and everything runs under Wine 6.0, but there is no real 95 box here. NT-family (XP and later) is the primary target.
5. **Threads only on NT** — `-mmt=N` uses the LZMA/LZMA2 thread pool; 95/98/ME silently fall back to single-threaded. PPMd encoding is always single-threaded.
6. **ANSI code page limits** — no CRT, ANSI only: non-ASCII file names degrade to `?` on a mismatched code page.
7. **7z only** — no RAR/ZIP/TAR. The goal is "the newest 7z engine that still boots on old hardware", not a full 7-Zip replacement.
8. **`-mhe` + `-mhc`** always uses LZMA (1 MB dict) for the encoded header, independent of `-mx`.
9. **Files > 4 GB** are theoretically fine (64-bit file offsets are used) but untested.
10. **"7-Zip" is a trademark of Igor Pavlov.** This project is unaffiliated and provides no official support.

---

## 📚 Documentation

- [CHANGELOG.md](CHANGELOG.md) — release history
- [CONTRIBUTING.md](CONTRIBUTING.md) — toolchain, source layout, test expectations, commit rules
- [docs/USER_GUIDE_zh.md](docs/USER_GUIDE_zh.md) — full manual (Chinese)
- [docs/DESIGN.md](docs/DESIGN.md) — porting strategy and layering (why not just compile 7-Zip)
- [docs/COMPATIBILITY.md](docs/COMPATIBILITY.md) — per-API Windows 95…11 compatibility matrix
- [docs/COMPAT.md](docs/COMPAT.md) — feature comparison: 7zx vs official 7-Zip CLI
- [docs/AI_DISCLOSURE.md](docs/AI_DISCLOSURE.md) — AI involvement and known risks
- [docs/README-win.txt](docs/README-win.txt) — plain-text readme shipped in the release zip (GBK)

---

## 📜 License

Original code in this project is [MIT licensed](LICENSE).

Third-party components and trademarks: [LICENSE-7Zip.md](LICENSE-7Zip.md). `third_party/lzma-sdk/` is Igor Pavlov's **LZMA SDK 26.06 pure C source (public domain)**, vendored unchanged with its `License.txt`. This is an independent implementation; no 7-Zip application source and no 7-Zip trademark is used.
