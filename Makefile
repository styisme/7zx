# 7zx -- 7-Zip engine port for Windows 95 .. Windows 11
#
#   make host     portable build for Linux, used by the regression tests
#   make win32    i686 PE, no CRT, subsystem 4.00  ->  dist/7zx.exe
#   make test     run the archive round-trip tests against the host build
#   make dist     version injection + win32 + zip the release
#
# The Windows build needs a mingw-w64 i686 cross compiler (or build on Windows
# with build\build_msvc6.bat / build_msvc2022.bat).

CROSS    ?= i686-w64-mingw32-
CC_WIN   ?= $(CROSS)gcc
WRES     ?= $(CROSS)windres
CC_HOST  ?= cc
SDK      := third_party/lzma-sdk/C

SDK_CORE := \
  $(SDK)/7zArcIn.c $(SDK)/7zDec.c $(SDK)/7zStream.c $(SDK)/7zBuf.c \
  $(SDK)/7zCrc.c $(SDK)/7zCrcOpt.c $(SDK)/CpuArch.c \
  $(SDK)/LzmaDec.c $(SDK)/Lzma2Dec.c \
  $(SDK)/Bra.c $(SDK)/Bra86.c $(SDK)/BraIA64.c $(SDK)/Delta.c \
  $(SDK)/Ppmd7.c $(SDK)/Ppmd7Dec.c $(SDK)/Ppmd7Enc.c $(SDK)/Bcj2.c $(SDK)/Bcj2Enc.c \
  $(SDK)/Aes.c $(SDK)/AesOpt.c $(SDK)/Sha256.c $(SDK)/Sha256Opt.c

# Encoder sources that must be built WITHOUT -DZ7_ST so that -mmt can use the
# match finder / block thread pools.  Single threaded behaviour is the default
# at run time (numTotalThreads = 1), so Win9x still gets the plain code path.
SDK_MT := \
  $(SDK)/LzmaEnc.c $(SDK)/LzFind.c $(SDK)/LzFindOpt.c \
  $(SDK)/Lzma2Enc.c $(SDK)/LzFindMt.c $(SDK)/MtCoder.c $(SDK)/MtDec.c $(SDK)/Threads.c

APP_CORE := src/util.c src/create.c src/extract.c src/update.c src/aes7z.c src/main.c

# read-only support for containers other than 7z (zip, tar, gzip, bzip2, xz,
# lzma, ISO9660) plus the shared inflate used by zip and gzip
XFMT_CORE := src/aligned.c src/xfmt.c src/xfmt_cli.c src/fmt/inflate.c src/fmt/fmt_zip.c \
             src/fmt/fmt_tar.c src/fmt/fmt_bz2.c src/fmt/fmt_iso.c src/fmt/fmt_cab.c src/fmt/fmt_zstd.c src/fmt/fmt_rar.c src/fmt/fmt_rar5.c src/fmt/fmt_lzh.c src/fmt/lzh1.c src/fmt/pm2.c src/fmt/fmt_ar.c src/fmt/fmt_cpio.c src/fmt/fmt_zcmp.c
XFMT_SDK  := $(SDK)/ZstdDec.c $(SDK)/Xxh64.c $(SDK)/XzDec.c $(SDK)/XzIn.c $(SDK)/Xz.c $(SDK)/XzCrc64.c $(SDK)/XzCrc64Opt.c

COMMON_DEFS := -DZ7_ST -DNDEBUG -DZ7_PPMD_SUPPORT
SDK_INC     := -I$(SDK) -Isrc

HOST_CFLAGS := -O2 -std=c99 -D_POSIX_C_SOURCE=200809L -DZ7X_NATIVE_FWD \
               $(COMMON_DEFS) $(SDK_INC) -Wall -Wextra -Wno-unused-parameter
HOST_SRC    := $(APP_CORE) $(XFMT_CORE) src/os/plat_posix.c src/sfx.c $(SDK_CORE) $(XFMT_SDK)
HOST_MT_OBJ := $(patsubst $(SDK)/%.c,obj/host/%.o,$(SDK_MT))
HOST_CFLAGS_MT := $(filter-out -DZ7_ST,$(HOST_CFLAGS))

# Win9x rules:
#   -march=i386   no CMOV/SSE, so 386/486 class CPUs can run it
#   -fno-builtin  no implicit libc calls (there is no CRT)
#   --subsystem 4.00  the PE subsystem version Windows 95 understands
# Flags only gcc knows; a clang based cross driver (llvm-mingw) is also
# supported, so they are probed instead of assumed.
CC_WIN_IS_GCC := $(shell $(CC_WIN) --version 2>/dev/null | grep -c "Free Software Foundation")
WIN_CFLAGS_GCC := $(if $(filter 0,$(CC_WIN_IS_GCC)),,-fno-tree-loop-distribute-patterns -fno-ident)
WIN_CFLAGS  := -march=i386 -mtune=i386 -O2 -std=c99 \
               -DWINVER=0x0400 -D_WIN32_WINNT=0x0400 \
               -fno-stack-protector -fno-asynchronous-unwind-tables \
               -fno-builtin $(WIN_CFLAGS_GCC) \
               $(COMMON_DEFS) $(SDK_INC) -Wall -Wextra -Wno-unused-parameter
WIN_SRC     := $(APP_CORE) $(XFMT_CORE) src/os/plat_win.c src/os/win9x_compat.c src/sfx.c $(SDK_CORE) $(XFMT_SDK)
WIN_MT_OBJ  := $(patsubst $(SDK)/%.c,obj/win/%.o,$(SDK_MT))
# USE_THREADS_CreateThread keeps the thread layer free of the CRT, which the
# no-CRT Windows build does not link.
WIN_CFLAGS_MT := $(filter-out -DZ7_ST,$(WIN_CFLAGS)) -DUSE_THREADS_CreateThread
WIN_LDFLAGS := -nostdlib -Wl,--subsystem,console -Wl,--entry,_zx_win_entry \
               -Wl,--major-subsystem-version,4 -Wl,--minor-subsystem-version,0 \
               -Wl,--stack,1048576 -lkernel32 -lgcc

all: host win32 ui shell sfx

host: dist/7zx
win32: dist/7zx.exe
ui: dist/7zxui.exe
shell: dist/7zxshellext.dll
sfx: dist/7zxsfs.exe

obj/host/%.o: $(SDK)/%.c
	@mkdir -p obj/host
	$(CC_HOST) $(HOST_CFLAGS_MT) -c -o $@ $<

obj/win/%.o: $(SDK)/%.c
	@mkdir -p obj/win
	$(CC_WIN) $(WIN_CFLAGS_MT) -c -o $@ $<

dist/7zx: $(HOST_SRC) $(HOST_MT_OBJ) src/z7x.h src/version_gen.h
	@mkdir -p dist
	$(CC_HOST) $(HOST_CFLAGS) $(HOST_SRC) $(HOST_MT_OBJ) -o $@ -lpthread

dist/version_info.o: src/res/version_info.rc
	@mkdir -p dist
	$(WRES) -I src/res -O coff -o $@ src/res/version_info.rc

UI_SRC     := $(WIN_SRC) src/ui/fm.c src/ui/dragout.c src/ui/lang_en.c
# The Chinese table is stored as UTF-8 and converted to the ANSI code page at
# start up (see lang_set() in fm.c), so any compiler can build it.
UI_OBJ     :=
UI_LDFLAGS := -nostdlib -Wl,--subsystem,windows -Wl,--entry,_zx_win_entry \
              -Wl,--major-subsystem-version,4 -Wl,--minor-subsystem-version,0 \
              -Wl,--stack,1048576 -lkernel32 -luser32 -lgdi32 -lshell32 -lcomdlg32 \
              -lole32 -ladvapi32 -lgcc

UI_SRC     += src/ui/lang_zh.c

dist/7zxui.exe: $(UI_SRC) $(UI_OBJ) $(WIN_MT_OBJ) dist/version_info.o src/z7x.h src/version_gen.h
	@mkdir -p dist
	$(CC_WIN) $(WIN_CFLAGS) -DZ7X_GUI_BUILD $(UI_SRC) $(UI_OBJ) $(WIN_MT_OBJ) dist/version_info.o \
	    -o $@ $(UI_LDFLAGS)

# The Explorer handler is a DLL: same no-CRT rules, plus advapi32 for the
# registry and --add-stdcall-alias so the exports are named DllRegisterServer
# rather than DllRegisterServer@0.
# Self extracting stub: the same engine, entered through zx_sfx_run() instead of
# the command line, so a packed archive needs no external extractor.
SFX_SRC     := $(WIN_SRC)
SFX_LDFLAGS := $(WIN_LDFLAGS)

dist/7zxsfs.exe: $(SFX_SRC) $(WIN_MT_OBJ) dist/version_info.o src/z7x.h src/version_gen.h
	@mkdir -p dist
	$(CC_WIN) $(WIN_CFLAGS) -DZ7X_SFX_BUILD $(SFX_SRC) $(WIN_MT_OBJ) dist/version_info.o \
	    -o $@ $(SFX_LDFLAGS)

SHELL_LDFLAGS := -nostdlib -shared -Wl,--entry,_DllMain@12 \
                 -Wl,--add-stdcall-alias \
                 -Wl,--major-subsystem-version,4 -Wl,--minor-subsystem-version,0 \
                 -lkernel32 -luser32 -ladvapi32 -lshell32 -lgcc

dist/7zxshellext.dll: src/shell/shellext.c
	@mkdir -p dist
	$(CC_WIN) $(WIN_CFLAGS) src/shell/shellext.c -o $@ $(SHELL_LDFLAGS)

dist/7zx.exe: $(WIN_SRC) $(WIN_MT_OBJ) dist/version_info.o src/z7x.h src/version_gen.h
	@mkdir -p dist
	$(CC_WIN) $(WIN_CFLAGS) $(WIN_SRC) $(WIN_MT_OBJ) dist/version_info.o \
	    -o $@ $(WIN_LDFLAGS)

test: host
	./tests/run_tests.sh

# release: inject the version, build the PE, ship exe + docs in one zip
release: win32 ui shell sfx
	python3 build/version_gen.py --print
	@ver=$$(sed -n '1p' VERSION); \
	cp -f docs/README-win.txt dist/README.txt; \
	cp -f LICENSE dist/LICENSE.txt; \
	cp -f docs/COMPATIBILITY.md dist/COMPATIBILITY.md; \
	cd dist && rm -f 7zx-*.zip && \
	  zip -q -9 "7zx-$$ver-win32.zip" 7zx.exe 7zxui.exe 7zxsfs.exe 7zxshellext.dll \
	       README.txt LICENSE.txt COMPATIBILITY.md && \
	  echo "dist/7zx-$$ver-win32.zip"

dist: release

clean:
	rm -rf dist obj build/__pycache__

.PHONY: all host win32 ui shell sfx test dist release clean
