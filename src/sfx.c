/* sfx.c -- self extracting archives for 7zx.
 *
 * Two modes share one file layout:  [stub exe][7z archive]
 *
 *   pack mode (7zx a -sfx out.exe ...):  find "7zxsfs.exe" next to 7zx.exe,
 *       copy it to out.exe and append the freshly created archive.
 *   stub mode (7zxsfs.exe):  work out where the PE image ends, then hand the
 *       rest of the file to the normal extraction engine.
 *
 * No CRT, ANSI APIs only, exactly like the rest of the program.
 */
#include "z7x.h"

#ifdef _WIN32
#include <windows.h>
#endif

#define SFX_MAGIC "7z\xBC\xAF\x27\x1C"

/* ------------------------------------------------------- locate the archive */
static U32 LE32(const U8 *p)
{
  return (U32)p[0] | ((U32)p[1] << 8) | ((U32)p[2] << 16) | ((U32)p[3] << 24);
}

static int LooksLikeStart(const U8 *h, U64 fileSize, U64 off)
{
  static const U8 sig[6] = { '7', 'z', (U8)0xBC, (U8)0xAF, 0x27, 0x1C };
  unsigned i;
  U64 nextOff, nextSize;
  for (i = 0; i < 6; i++) if (h[i] != sig[i]) return 0;
  if (h[6] != 0 || h[7] != 4) return 0;
  nextOff = (U64)LE32(h + 12) | ((U64)LE32(h + 16) << 32);
  nextSize = (U64)LE32(h + 20) | ((U64)LE32(h + 24) << 32);
  if (off + 32 + nextOff + nextSize > fileSize) return 0;
  /* the start header CRC covers bytes 12..31 and keeps false hits out */
  return zx_crc32(0, h + 12, 20) == LE32(h + 8);
}

/* Offset of the appended archive inside "path"; 0 if there is none. */
int zx_sfx_image_size(const char *path, U64 *out)
{
  ZxFile f;
  U64 fileSize, pos = 0;
  U8 *buf;
  const U32 bufsz = 64 * 1024;

  *out = 0;
  if (!zx_open_read(&f, path)) return 0;
  fileSize = zx_size(&f);
  buf = (U8 *)zx_alloc(bufsz + 32);
  if (!buf) { zx_close(&f); return 0; }

  while (pos + 32 <= fileSize) {
    U32 want = bufsz;
    U32 got, i;
    if (pos + want + 32 > fileSize) want = (U32)(fileSize - pos);
    if (!zx_seek(&f, pos)) break;
    got = zx_read(&f, buf, want);
    if (got < 32) break;
    for (i = 0; i + 32 <= got; i++) {
      if (buf[i] != '7' || buf[i + 1] != 'z') continue;
      if (LooksLikeStart(buf + i, fileSize, pos + i)) {
        *out = pos + i;
        zx_free(buf);
        zx_close(&f);
        return 1;
      }
    }
    if (got <= 32) break;
    pos += got - 32;                 /* overlap so a header is never split */
  }
  zx_free(buf);
  zx_close(&f);
  return 0;
}

/* ---------------------------------------------------------------- stub mode */
#ifdef Z7X_SFX_BUILD
static char g_self[Z7X_PATH_MAX];
static char g_tmp[Z7X_PATH_MAX];

static void SelfPath(void)
{
  DWORD n = GetModuleFileNameA(NULL, g_self, (DWORD)sizeof(g_self));
  if (n == 0 || n >= sizeof(g_self)) g_self[0] = 0;
}

static void TempPath(void)
{
  char dir[Z7X_PATH_MAX];
  DWORD n = GetTempPathA((DWORD)sizeof(dir), dir);
  unsigned i = 0;
  g_tmp[0] = 0;
  if (n == 0 || n >= sizeof(dir)) { dir[0] = '.'; dir[1] = 0; n = 1; }
  for (i = 0; i < n && i + 2 < sizeof(g_tmp); i++) g_tmp[i] = dir[i];
  g_tmp[i] = 0;
  zx_strcat(g_tmp, sizeof(g_tmp), "7zx-sfx-");
  {
    char num[16];
    U32 pid = (U32)GetCurrentProcessId();
    unsigned k = 0;
    if (!pid) pid = 1;
    while (pid && k < sizeof(num) - 1) { num[k++] = (char)('0' + pid % 10); pid /= 10; }
    num[k] = 0;
    { unsigned a = 0, b = k ? k - 1 : 0;
      while (a < b) { char t = num[a]; num[a] = num[b]; num[b] = t; a++; b--; } }
    zx_strcat(g_tmp, sizeof(g_tmp), num);
  }
  zx_strcat(g_tmp, sizeof(g_tmp), ".7z");
}

int zx_sfx_run(void)
{
  U64 imgSize = 0, total;
  ZxFile src, dst;
  U8 *buf;
  U32 got;
  ZxOptions opt;
  int rc;

  SelfPath();
  if (!g_self[0]) { zx_outs("\nERROR: cannot locate this executable\n"); return 2; }
  if (!zx_sfx_image_size(g_self, &imgSize)) {
    zx_outs("\nERROR: not a self extracting archive\n");
    return 2;
  }
  if (!zx_open_read(&src, g_self)) { zx_outs("\nERROR: cannot open itself\n"); return 2; }
  total = zx_size(&src);
  if (total <= imgSize) {
    zx_close(&src);
    zx_outs("\nERROR: no archive is attached to this executable\n");
    return 2;
  }
  TempPath();
  if (!zx_open_new(&dst, g_tmp)) {
    zx_close(&src);
    zx_outs("\nERROR: cannot write to the temp directory\n");
    return 2;
  }
  buf = (U8 *)zx_alloc(64 * 1024);
  if (!buf) { zx_close(&src); zx_close(&dst); return 2; }
  zx_seek(&src, imgSize);
  for (;;) {
    got = zx_read(&src, buf, 64 * 1024);
    if (!got) break;
    if (!zx_write(&dst, buf, got)) break;
  }
  zx_free(buf);
  zx_close(&src);
  zx_close(&dst);

  zx_options_init(&opt);
  opt.overwrite = 1;
  rc = zx_archive_read(g_tmp, ".", 'x', &opt, NULL, 0);
  zx_unlink(g_tmp);
  return rc;
}
#endif /* Z7X_SFX_BUILD */

/* ---------------------------------------------------------------- pack mode */
#ifndef _WIN32
/* SFX stubs are PE images: the POSIX build only needs the switch to fail
 * cleanly so the tests can run on Linux. */
int zx_sfx_pack(const char *outPath, const char *arcPath)
{
  (void)outPath;
  (void)arcPath;
  zx_outs("\nERROR: -sfx is only available in the Windows build\n");
  return 0;
}
#else
int zx_sfx_pack(const char *outPath, const char *arcPath)
{
  ZxFile in, out;
  U8 *buf;
  U32 got;
  U64 imgSize = 0;
  char stub[Z7X_PATH_MAX];
  unsigned n = 0, i;
  int ok = 0;

  (void)imgSize;

  /* the stub lives next to this executable */
  {
    DWORD len = GetModuleFileNameA(NULL, stub, (DWORD)sizeof(stub));
    if (len == 0 || len >= sizeof(stub)) return 0;
    while (len && stub[len - 1] != '\\' && stub[len - 1] != '/') len--;
    n = len;
  }
  {
    static const char name[] = "7zxsfs.exe";
    if (n + sizeof(name) >= sizeof(stub)) return 0;
    for (i = 0; i < sizeof(name); i++) stub[n + i] = name[i];
  }
  if (!zx_exists(stub)) {
    zx_outs("\nERROR: 7zxsfs.exe must sit next to 7zx.exe to build an SFX\n");
    return 0;
  }

  in.h = 0;
  out.h = 0;
  if (!zx_open_read(&in, stub) || !zx_open_new(&out, outPath)) {
    if (in.h) zx_close(&in);
    zx_outs("\nERROR: cannot write the self extracting archive\n");
    return 0;
  }
  buf = (U8 *)zx_alloc(64 * 1024);
  if (!buf) { zx_close(&in); zx_close(&out); return 0; }
  for (;;) {
    got = zx_read(&in, buf, 64 * 1024);
    if (!got) break;
    if (!zx_write(&out, buf, got)) goto done;
  }
  zx_close(&in);
  in.h = 0;
  if (!zx_open_read(&in, arcPath)) goto done;
  for (;;) {
    got = zx_read(&in, buf, 64 * 1024);
    if (!got) break;
    if (!zx_write(&out, buf, got)) goto done;
  }
  ok = 1;
done:
  zx_free(buf);
  if (in.h) zx_close(&in);
  zx_close(&out);
  return ok;
}
#endif /* _WIN32 */
