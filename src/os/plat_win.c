/* plat_win.c -- Win32 ANSI platform layer, built WITHOUT the C runtime.
 *
 * Rules that keep this binary runnable from Windows 95 up to Windows 11:
 *   - only kernel32 / user32 imports that already existed in Windows 95
 *     (no GetFileSizeEx, no SetFilePointerEx, no FindFirstFileEx,
 *      no GetLongPathName, no InitializeCriticalSection, no threads)
 *   - ANSI (A) APIs only, because Windows 95 has no Unicode layer
 *   - no CRT: our own memcpy/memset/heap/console/argv, our own entry point
 *   - i386 instruction set only, so 386/486 class machines do not fault
 */
#define WINVER 0x0400
#define _WIN32_WINNT 0x0400
#define WIN32_LEAN_AND_MEAN
#define NOGDI
#define NOUSER

#include <windows.h>

#include "z7x.h"

/* ------------------------------------------------------------------ libc bits */
void *memcpy(void *dst, const void *src, size_t n)
{
  U8 *d = (U8 *)dst;
  const U8 *s = (const U8 *)src;
  while (n--) *d++ = *s++;
  return dst;
}

void *memmove(void *dst, const void *src, size_t n)
{
  U8 *d = (U8 *)dst;
  const U8 *s = (const U8 *)src;
  if (d == s || n == 0) return dst;
  if (d < s) { while (n--) *d++ = *s++; }
  else {
    d += n;
    s += n;
    while (n--) *--d = *--s;
  }
  return dst;
}

void *memset(void *dst, int c, size_t n)
{
  U8 *d = (U8 *)dst;
  while (n--) *d++ = (U8)c;
  return dst;
}

int memcmp(const void *a, const void *b, size_t n)
{
  const U8 *x = (const U8 *)a, *y = (const U8 *)b;
  while (n--) {
    if (*x != *y) return (int)*x - (int)*y;
    x++; y++;
  }
  return 0;
}

size_t strlen(const char *s)
{
  size_t n = 0;
  while (s[n]) n++;
  return n;
}

/* ------------------------------------------------------------------ memory */
void *zx_alloc(size_t n)
{
  return HeapAlloc(GetProcessHeap(), 0, n ? (SIZE_T)n : 1);
}

void *zx_zalloc(size_t n)
{
  return HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, n ? (SIZE_T)n : 1);
}

void zx_free(void *p)
{
  if (p) HeapFree(GetProcessHeap(), 0, p);
}

/* ----------------------------------------------------------------- console */
static HANDLE con_handle(void)
{
  return GetStdHandle(STD_OUTPUT_HANDLE);
}

void zx_out(const char *s, size_t n)
{
  void (*sink)(const char *, size_t) = (void (*)(const char *, size_t))zx_output_sink();
  if (sink) { if (n) sink(s, n); return; }
  while (n) {
    DWORD chunk = (DWORD)(n > 16384 ? 16384 : n);
    DWORD written = 0;
    if (!WriteFile(con_handle(), s, chunk, &written, NULL) || written == 0) return;
    s += written;
    n -= written;
  }
}

void zx_outs(const char *s)
{
  zx_out(s, zx_strlen(s));
}

void zx_outi(U64 v)
{
  char buf[24];
  int i = 0;
  if (v == 0) { zx_out("0", 1); return; }
  while (v && i < (int)sizeof(buf)) {
    buf[i++] = (char)('0' + (int)(v % 10));
    v /= 10;
  }
  while (i--) zx_out(&buf[i], 1);
}

void zx_outpad(U64 v, int width)
{
  char buf[24];
  int i = 0, n;
  if (v == 0) buf[i++] = '0';
  while (v) {
    buf[i++] = (char)('0' + (int)(v % 10));
    v /= 10;
  }
  for (n = width - i; n > 0; n--) zx_out(" ", 1);
  while (i--) zx_out(&buf[i], 1);
}

void zx_outhex(U32 v, int digits)
{
  static const char *hx = "0123456789ABCDEF";
  char buf[8];
  int i;
  if (digits > 8) digits = 8;
  for (i = 0; i < digits; i++) buf[i] = hx[(v >> (4 * (digits - 1 - i))) & 0xF];
  zx_out(buf, (size_t)digits);
}

void zx_outsize(U64 v)
{
  char buf[24];
  U64 shown;
  int i = 0, n;
  char suffix = 0;
  if (v < 1024) { shown = v; }
  else if (v < (1024ull << 20)) { shown = (v + 512) >> 10; suffix = 'K'; }
  else { shown = (v + (1u << 19)) >> 20; suffix = 'M'; }
  if (shown == 0) buf[i++] = '0';
  while (shown) {
    buf[i++] = (char)('0' + (int)(shown % 10));
    shown /= 10;
  }
  for (n = 12 - i - (suffix ? 1 : 0); n > 0; n--) zx_out(" ", 1);
  while (i--) zx_out(&buf[i], 1);
  if (suffix) zx_out(&suffix, 1);
}

void zx_flush(void) { }

/* ------------------------------------------------------------ long paths */
/* Windows NT accepts "\\?\C:\very\long\path" up to 32767 characters, but that
 * form rejects relative paths and any "." / ".." component, and Win9x does not
 * know the prefix at all.  So: only paths that need it are converted, and only
 * after being made absolute and lexically normalised. */
static void MakeAbs(const char *in, char *out, size_t cap)
{
  char tmp[Z7X_PATH_MAX + 8];
  size_t o = 0, i = 0;
  char *seg[64];
  unsigned nseg = 0;

  if (in[0] && in[1] == ':') {
    for (i = 0; in[i] && o + 1 < sizeof(tmp); i++) tmp[o++] = in[i];
  } else if (in[0] == '\\' && in[1] == '\\') {
    for (i = 0; in[i] && o + 1 < sizeof(tmp); i++) tmp[o++] = in[i];
  } else {
    DWORD got = GetCurrentDirectoryA((DWORD)sizeof(tmp), tmp);
    if (got == 0 || got >= sizeof(tmp)) { zx_strcpy(out, cap, in); return; }
    o = 0;
    while (tmp[o]) o++;                     /* keep the drive prefix "C:" */
    if (o && tmp[o - 1] != '\\') tmp[o++] = '\\';
    for (i = 0; in[i] && o + 1 < sizeof(tmp); i++) tmp[o++] = in[i];
  }
  tmp[o] = 0;

  /* textually resolve "." and ".." so the \\?\ form stays legal */
  {
    size_t start = 0;
    if (tmp[0] && tmp[1] == ':') start = 2;
    while (tmp[start] == '\\') start++;
    o = start;
    while (tmp[o]) {
      size_t e = o, len, next;
      while (tmp[e] && tmp[e] != '\\') e++;
      len = e - o;
      next = (tmp[e] == '\\') ? e + 1 : e;
      if (len == 1 && tmp[o] == '.') {
        /* drop */
      } else if (len == 2 && tmp[o] == '.' && tmp[o + 1] == '.') {
        if (nseg) nseg--;
      } else if (len && nseg < (unsigned)(sizeof(seg) / sizeof(seg[0]))) {
        seg[nseg++] = tmp + o;
        tmp[e] = 0;
      }
      o = next;
    }
  }
  {
    size_t w = 0;
    unsigned k;
    for (k = 0; k < (unsigned)((tmp[0] && tmp[1] == ':') ? 2 : 0) && w + 1 < cap; k++)
      out[w++] = tmp[k];
    for (k = 0; k < nseg; k++) {
      size_t len = 0;
      if (w + 1 < cap) out[w++] = '\\';
      while (seg[k][len] && w + 1 < cap) out[w++] = seg[k][len++];
    }
    out[w] = 0;
  }
}

static const char *ExtPath(const char *path, char *buf, size_t cap)
{
  char abs[Z7X_PATH_MAX + 8];
  size_t n = 0, o = 0, i;
  if (!path) return path;
  while (path[n]) n++;
  if (n < 248 || n + 10 >= cap) return path;
  if (zx_os_is_win9x()) return path;
  if (path[0] == '\\' && path[1] == '\\' && path[2] == '?' && path[3] == '\\')
    return path;

  MakeAbs(path, abs, sizeof(abs));
  n = 0;
  while (abs[n]) n++;
  if (n == 0 || n + 10 >= cap) return path;

  if (abs[0] && abs[1] == ':' && abs[2] == '\\') {
    buf[0] = '\\'; buf[1] = '\\'; buf[2] = '?'; buf[3] = '\\';
    o = 4;
    i = 0;
  } else if (abs[0] == '\\' && abs[1] == '\\') {
    buf[0] = '\\'; buf[1] = '\\'; buf[2] = '?'; buf[3] = '\\';
    buf[4] = 'U'; buf[5] = 'N'; buf[6] = 'C'; buf[7] = '\\';
    o = 8;
    i = 2;
  } else {
    return path;
  }
  for (; abs[i] && o + 1 < cap; i++) buf[o++] = (abs[i] == '/') ? '\\' : abs[i];
  buf[o] = 0;
  return buf;
}

/* ------------------------------------------------------------------- files */
int zx_open_read(ZxFile *f, const char *path)
{
  char xb[Z7X_PATH_MAX + 8];
  HANDLE h = CreateFileA(ExtPath(path, xb, sizeof(xb)), GENERIC_READ,
                         FILE_SHARE_READ | FILE_SHARE_WRITE,
                         NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
  if (h == INVALID_HANDLE_VALUE) return 0;
  f->h = (void *)h;
  return 1;
}

int zx_os_is_win9x(void)
{
  /* GetVersion(): bit 31 set means Windows 9x/ME.  The SDK thread layer uses
   * CreateEventW/CreateSemaphoreW, which Win9x only stubs out. */
  return ((DWORD)GetVersion() & 0x80000000u) != 0;
}

int zx_open_new(ZxFile *f, const char *path)
{
  /* share write as well: -v volumes keep a second handle on part 1 to patch
   * the start header after the data has been written */
  char xb[Z7X_PATH_MAX + 8];
  HANDLE h = CreateFileA(ExtPath(path, xb, sizeof(xb)), GENERIC_READ | GENERIC_WRITE,
                         FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, CREATE_ALWAYS,
                         FILE_ATTRIBUTE_NORMAL, NULL);
  if (h == INVALID_HANDLE_VALUE) return 0;
  f->h = (void *)h;
  return 1;
}

int zx_open_append(ZxFile *f, const char *path)
{
  char xb[Z7X_PATH_MAX + 8];
  HANDLE h = CreateFileA(ExtPath(path, xb, sizeof(xb)), GENERIC_WRITE,
                         FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_ALWAYS,
                         FILE_ATTRIBUTE_NORMAL, NULL);
  if (h == INVALID_HANDLE_VALUE) return 0;
  if (SetFilePointer(h, 0, NULL, FILE_END) == INVALID_SET_FILE_POINTER) {
    DWORD e = GetLastError();
    if (e != NO_ERROR) { CloseHandle(h); return 0; }
  }
  f->h = (void *)h;
  return 1;
}

U32 zx_read_stdin(void *buf, U32 len)
{
  DWORD got = 0;
  HANDLE h;
  if (!len) return 0;
  h = GetStdHandle(STD_INPUT_HANDLE);
  if (h == INVALID_HANDLE_VALUE || !h) return 0;
  if (!ReadFile(h, buf, (DWORD)len, &got, NULL)) return 0;
  return (U32)got;
}

U32 zx_read(ZxFile *f, void *buf, U32 len)
{
  DWORD got = 0;
  if (!len) return 0;
  if (!ReadFile((HANDLE)f->h, buf, (DWORD)len, &got, NULL)) return 0;
  return (U32)got;
}

int zx_write(ZxFile *f, const void *buf, U32 len)
{
  const char *p = (const char *)buf;
  while (len) {
    DWORD chunk = (DWORD)(len > 32768 ? 32768 : len);
    DWORD done = 0;
    if (!WriteFile((HANDLE)f->h, p, chunk, &done, NULL) || done == 0) return 0;
    p += done;
    len -= (U32)done;
  }
  return 1;
}

int zx_seek(ZxFile *f, U64 pos)
{
  LONG high = (LONG)(pos >> 32);
  DWORD low = (DWORD)(pos & 0xFFFFFFFFu);
  DWORD r = SetFilePointer((HANDLE)f->h, (LONG)low, &high, FILE_BEGIN);
  if (r == INVALID_SET_FILE_POINTER && GetLastError() != NO_ERROR) return 0;
  return 1;
}

U64 zx_tell(ZxFile *f)
{
  LONG high = 0;
  DWORD low = SetFilePointer((HANDLE)f->h, 0, &high, FILE_CURRENT);
  if (low == INVALID_SET_FILE_POINTER && GetLastError() != NO_ERROR) return 0;
  return ((U64)(U32)high << 32) | (U64)low;
}

U64 zx_size(ZxFile *f)
{
  DWORD high = 0;
  DWORD low = GetFileSize((HANDLE)f->h, &high);
  if (low == INVALID_FILE_SIZE && GetLastError() != NO_ERROR) return 0;
  return ((U64)high << 32) | (U64)low;
}

void zx_close(ZxFile *f)
{
  if (f->h) CloseHandle((HANDLE)f->h);
  f->h = NULL;
}

int zx_exists(const char *path)
{
  char xb[Z7X_PATH_MAX + 8];
  return GetFileAttributesA(ExtPath(path, xb, sizeof(xb))) != 0xFFFFFFFFu;
}

int zx_unlink(const char *path)
{
  char xb[Z7X_PATH_MAX + 8];
  return DeleteFileA(ExtPath(path, xb, sizeof(xb))) ? 1 : 0;
}

int zx_rmdir(const char *path)
{
  char xb[Z7X_PATH_MAX + 8];
  return RemoveDirectoryA(ExtPath(path, xb, sizeof(xb))) ? 1 : 0;
}

int zx_rename(const char *from, const char *to)
{
  /* MoveFileA exists on Windows 95; it does not overwrite, which is what we want */
  char xb1[Z7X_PATH_MAX + 8], xb2[Z7X_PATH_MAX + 8];
  return MoveFileA(ExtPath(from, xb1, sizeof(xb1)),
                   ExtPath(to, xb2, sizeof(xb2))) ? 1 : 0;
}

/* --------------------------------------------------------------- directory */
typedef struct {
  HANDLE h;
  WIN32_FIND_DATAA fd;
} WinDir;

int zx_dir_open(ZxDirIter *it, const char *dir)
{
  char pat[Z7X_PATH_MAX + 4];
  WinDir *wd;
  if (dir && *dir) zx_path_join(pat, sizeof(pat), dir, "*");
  else zx_strcpy(pat, sizeof(pat), "*");
  wd = (WinDir *)zx_alloc(sizeof(WinDir));
  if (!wd) return 0;
  {
    char xb[Z7X_PATH_MAX + 8];
    wd->h = FindFirstFileA(ExtPath(pat, xb, sizeof(xb)), &wd->fd);
  }
  if (wd->h == INVALID_HANDLE_VALUE) { zx_free(wd); return 0; }
  it->h = wd;
  zx_strcpy(it->name, sizeof(it->name), wd->fd.cFileName);
  it->size = ((U64)wd->fd.nFileSizeHigh << 32) | (U64)wd->fd.nFileSizeLow;
  it->attrib = wd->fd.dwFileAttributes;
  it->mtime = ((U64)wd->fd.ftLastWriteTime.dwHighDateTime << 32) |
              (U64)wd->fd.ftLastWriteTime.dwLowDateTime;
  return 1;
}

int zx_dir_next(ZxDirIter *it)
{
  WinDir *wd = (WinDir *)it->h;
  for (;;) {
    if (!FindNextFileA(wd->h, &wd->fd)) return 0;
    if (zx_streq(wd->fd.cFileName, ".") || zx_streq(wd->fd.cFileName, "..")) continue;
    zx_strcpy(it->name, sizeof(it->name), wd->fd.cFileName);
    it->size = ((U64)wd->fd.nFileSizeHigh << 32) | (U64)wd->fd.nFileSizeLow;
    it->attrib = wd->fd.dwFileAttributes;
    it->mtime = ((U64)wd->fd.ftLastWriteTime.dwHighDateTime << 32) |
                (U64)wd->fd.ftLastWriteTime.dwLowDateTime;
    return 1;
  }
}

void zx_dir_close(ZxDirIter *it)
{
  WinDir *wd = (WinDir *)it->h;
  if (!wd) return;
  if (wd->h != INVALID_HANDLE_VALUE) FindClose(wd->h);
  zx_free(wd);
  it->h = NULL;
}

int zx_stat(const char *path, U64 *size, U32 *attrib, U64 *mtime, Bool *is_dir)
{
  WIN32_FIND_DATAA fd;
  char xb[Z7X_PATH_MAX + 8];
  HANDLE h = FindFirstFileA(ExtPath(path, xb, sizeof(xb)), &fd);
  if (h == INVALID_HANDLE_VALUE) return 0;
  FindClose(h);
  if (size) *size = ((U64)fd.nFileSizeHigh << 32) | (U64)fd.nFileSizeLow;
  if (attrib) *attrib = fd.dwFileAttributes;
  if (mtime) *mtime = ((U64)fd.ftLastWriteTime.dwHighDateTime << 32) |
                      (U64)fd.ftLastWriteTime.dwLowDateTime;
  if (is_dir) *is_dir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ? 1 : 0;
  return 1;
}

int zx_mkdir(const char *path)
{
  char xb[Z7X_PATH_MAX + 8];
  if (CreateDirectoryA(ExtPath(path, xb, sizeof(xb)), NULL)) return 1;
  return GetLastError() == ERROR_ALREADY_EXISTS;
}

int zx_set_mtime(const char *path, U64 ft)
{
  HANDLE h;
  FILETIME fileTime;
  BOOL ok;
  char xb[Z7X_PATH_MAX + 8];
  h = CreateFileA(ExtPath(path, xb, sizeof(xb)), GENERIC_WRITE,
                  FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                  OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
  if (h == INVALID_HANDLE_VALUE) return 0;
  fileTime.dwLowDateTime = (DWORD)(ft & 0xFFFFFFFFu);
  fileTime.dwHighDateTime = (DWORD)(ft >> 32);
  ok = SetFileTime(h, NULL, NULL, &fileTime);
  CloseHandle(h);
  return ok ? 1 : 0;
}

int zx_set_attrib(const char *path, U32 attr)
{
  char xb[Z7X_PATH_MAX + 8];
  return SetFileAttributesA(ExtPath(path, xb, sizeof(xb)), attr) ? 1 : 0;
}

U64 zx_now_ft(void)
{
  SYSTEMTIME st;
  FILETIME ft;
  GetSystemTime(&st);
  if (!SystemTimeToFileTime(&st, &ft)) return 0;
  return ((U64)ft.dwHighDateTime << 32) | (U64)ft.dwLowDateTime;
}

void zx_ft_to_parts(U64 ft, U32 *y, U32 *mo, U32 *d, U32 *hh, U32 *mi, U32 *ss)
{
  FILETIME utc, local;
  SYSTEMTIME st;
  utc.dwLowDateTime = (DWORD)(ft & 0xFFFFFFFFu);
  utc.dwHighDateTime = (DWORD)(ft >> 32);
  zx_memset(&st, 0, sizeof(st));
  if (FileTimeToLocalFileTime(&utc, &local) && FileTimeToSystemTime(&local, &st)) {
    *y = st.wYear; *mo = st.wMonth; *d = st.wDay;
    *hh = st.wHour; *mi = st.wMinute; *ss = st.wSecond;
  } else {
    *y = *mo = *d = *hh = *mi = *ss = 0;
  }
}

/* ---------------------------------------------------------------- charset */
unsigned zx_ansi_to_utf16(const char *src, U8 *dst, unsigned cap)
{
  int n;
  if (cap < 4) return 0;
  n = MultiByteToWideChar(CP_ACP, 0, src, -1, (LPWSTR)dst, (int)(cap / 2));
  if (n <= 0) return 0;
  return (unsigned)n * 2u;
}

unsigned zx_utf16_to_ansi(const U8 *src, unsigned srcBytes, char *dst, unsigned cap)
{
  int n;
  if (cap < 2 || srcBytes < 2) {
    if (cap) dst[0] = 0;
    return cap ? 1 : 0;
  }
  n = WideCharToMultiByte(CP_ACP, 0, (LPCWSTR)src, (int)(srcBytes / 2),
                          dst, (int)cap, NULL, NULL);
  if (n <= 0) { dst[0] = 0; return 1; }
  if ((unsigned)n >= cap) n = (int)cap - 1;
  if (dst[n - 1] != 0 && (unsigned)n < cap) dst[n] = 0;
  return (unsigned)n;
}

/* ------------------------------------------------------------- entry point */
static void parse_cmdline(char *line, char **argv, int maxArgs, int *argc)
{
  char *p = line;
  char *out = line;
  int n = 0;

  while (*p) {
    while (*p == ' ' || *p == '\t') p++;
    if (!*p) break;
    if (n >= maxArgs - 1) break;
    argv[n++] = out;
    {
      int inQuotes = 0;
      while (*p) {
        if (!inQuotes && (*p == ' ' || *p == '\t')) break;
        if (*p == '"') { inQuotes = !inQuotes; p++; continue; }
        if (*p == '\\') {
          char *q = p;
          int backslashes = 0;
          while (*q == '\\') { backslashes++; q++; }
          if (*q == '"') {
            int i;
            for (i = 0; i < backslashes / 2; i++) *out++ = '\\';
            if (backslashes & 1) { *out++ = '"'; q++; }
            p = q;
            continue;
          } else {
            int i;
            for (i = 0; i < backslashes; i++) *out++ = '\\';
            p = q;
            continue;
          }
        }
        *out++ = *p++;
      }
    }
    *out++ = 0;
  }
  argv[n] = NULL;
  *argc = n;
}

/* --------------------------------------------------------- shell integration
 * The Explorer context menu lives in 7zxshellext.dll.  We do not want the
 * console exe to drag in advapi32, so the DLL is loaded here and asked to
 * register itself (LoadLibrary + DllRegisterServer is exactly what regsvr32
 * does, only without spawning it).
 */
int zx_shell_reg(int unregister)
{
  char exe[Z7X_PATH_MAX];
  char dll[Z7X_PATH_MAX];
  HMODULE mod;
  HRESULT (__stdcall *fn)(void);
  DWORD n;
  int i, cut = -1, rc;

  n = GetModuleFileNameA(NULL, exe, (DWORD)sizeof(exe));
  if (!n || n >= sizeof(exe)) {
    zx_outs("\nERROR: cannot locate 7zx.exe\n");
    return 2;
  }
  for (i = 0; exe[i]; i++)
    if (exe[i] == '\\' || exe[i] == '/') cut = i;
  if (cut >= 0) exe[cut + 1] = 0; else exe[0] = 0;
  zx_strcpy(dll, sizeof(dll), exe);
  zx_strcat(dll, sizeof(dll), "7zxshellext.dll");

  if (!zx_exists(dll)) {
    zx_outs("\nERROR: 7zxshellext.dll is not next to 7zx.exe\n");
    zx_outs("       keep both files in the same folder\n");
    return 2;
  }
  mod = LoadLibraryA(dll);
  if (!mod) {
    zx_outs("\nERROR: cannot load ");
    zx_outs(dll);
    zx_outs("\n");
    return 2;
  }
  fn = (HRESULT (__stdcall *)(void))GetProcAddress(mod,
        unregister ? "DllUnregisterServer" : "DllRegisterServer");
  if (!fn) {
    zx_outs("\nERROR: the DLL has no registration entry point\n");
    FreeLibrary(mod);
    return 2;
  }
  rc = (int)fn();
  FreeLibrary(mod);

  if (rc != 0) {
    zx_outs("\nERROR: registry update failed (run as a user that may write"
            " HKEY_CLASSES_ROOT)\n");
    return 2;
  }
  zx_outs(unregister ? "\nExplorer context menu removed.\n"
                     : "\nExplorer context menu installed"
                       " (right-click a .7z file or a folder).\n");
  return 0;
}

void zx_win_entry(void)
{
  char *line = GetCommandLineA();
  size_t len = line ? strlen(line) : 0;
  char *copy = (char *)zx_alloc(len + 4);
  char *argv[64];
  int argc = 0;
  int rc;

  if (!copy) ExitProcess(2);
  if (len) memcpy(copy, line, len);
  copy[len] = 0;

  parse_cmdline(copy, argv, 64, &argc);
  if (argc == 0) {
    argv[0] = (char *)"7zx";
    argv[1] = NULL;
    argc = 1;
  }
#ifdef Z7X_GUI_BUILD
  rc = zx_ui_main(argc, argv);
#else
  rc = zx_main(argc, argv);
#endif
  ExitProcess((UINT)rc);
}
