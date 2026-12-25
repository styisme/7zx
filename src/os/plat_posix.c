/* plat_posix.c -- POSIX implementation of the platform layer.
 * Used only for the host (Linux) verification build and the regression tests;
 * the shipped Windows binary uses plat_win.c instead.
 */
#include "z7x.h"

#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <dirent.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <errno.h>

#define FT_UNIX_DIFF 116444736000000000ULL   /* 1601 -> 1970 in 100ns ticks */

void *zx_alloc(size_t n) { return malloc(n ? n : 1); }
void *zx_zalloc(size_t n) { return calloc(1, n ? n : 1); }
void  zx_free(void *p) { free(p); }

void zx_out(const char *s, size_t n)
{
  void (*sink)(const char *, size_t) = (void (*)(const char *, size_t))zx_output_sink();
  if (sink) { if (n) sink(s, n); return; }
  if (n) fwrite(s, 1, n, stdout);
}
void zx_outs(const char *s) { fputs(s, stdout); fflush(stdout); }
void zx_outi(U64 v) { printf("%llu", (unsigned long long)v); }
void zx_outpad(U64 v, int width) { printf("%*llu", width, (unsigned long long)v); }
void zx_outhex(U32 v, int digits)
{
  static const char *hx = "0123456789ABCDEF";
  char buf[16];
  int i;
  if (digits > 8) digits = 8;
  for (i = 0; i < digits; i++) buf[i] = hx[(v >> (4 * (digits - 1 - i))) & 0xF];
  fwrite(buf, 1, (size_t)digits, stdout);
}
void zx_outsize(U64 v)
{
  if (v < 1024u) printf("%12llu", (unsigned long long)v);
  else if (v < (1024ull << 20))
    printf("%11lluK", (unsigned long long)((v + 512) >> 10));
  else
    printf("%11lluM", (unsigned long long)((v + (1u << 19)) >> 20));
}
void zx_flush(void) { fflush(stdout); }

int zx_open_read(ZxFile *f, const char *path)
{
  int fd = open(path, O_RDONLY);
  if (fd < 0) return 0;
  f->h = (void *)(long)(fd + 1);
  return 1;
}

int zx_open_new(ZxFile *f, const char *path)
{
  int fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0666);
  if (fd < 0) return 0;
  f->h = (void *)(long)(fd + 1);
  return 1;
}

int zx_open_append(ZxFile *f, const char *path)
{
  int fd = open(path, O_WRONLY | O_APPEND);
  if (fd < 0) return 0;
  f->h = (void *)(long)(fd + 1);
  return 1;
}

int zx_os_is_win9x(void) { return 0; }

U32 zx_read_stdin(void *buf, U32 len)
{
  ssize_t r;
  if (!len) return 0;
  do { r = read(0, buf, len); } while (r < 0 && errno == EINTR);
  return r > 0 ? (U32)r : 0;
}

U32 zx_read(ZxFile *f, void *buf, U32 len)
{
  int fd = (int)(long)f->h - 1;
  ssize_t r = read(fd, buf, len);
  return r > 0 ? (U32)r : 0;
}

int zx_write(ZxFile *f, const void *buf, U32 len)
{
  int fd = (int)(long)f->h - 1;
  const char *p = (const char *)buf;
  while (len) {
    ssize_t r = write(fd, p, len);
    if (r <= 0) return 0;
    p += r;
    len -= (U32)r;
  }
  return 1;
}

int zx_seek(ZxFile *f, U64 pos)
{
  int fd = (int)(long)f->h - 1;
  return lseek(fd, (off_t)pos, SEEK_SET) >= 0;
}

U64 zx_tell(ZxFile *f)
{
  int fd = (int)(long)f->h - 1;
  off_t p = lseek(fd, 0, SEEK_CUR);
  return p < 0 ? 0 : (U64)p;
}

U64 zx_size(ZxFile *f)
{
  int fd = (int)(long)f->h - 1;
  struct stat st;
  if (fstat(fd, &st) != 0) return 0;
  return (U64)st.st_size;
}

void zx_close(ZxFile *f)
{
  int fd;
  if (!f->h) return;
  fd = (int)(long)f->h - 1;
  close(fd);
  f->h = NULL;
}

int zx_exists(const char *path)
{
  struct stat st;
  return stat(path, &st) == 0;
}

int zx_unlink(const char *path) { return remove(path) == 0; }

int zx_rmdir(const char *path) { return rmdir(path) == 0; }

int zx_rename(const char *from, const char *to) { return rename(from, to) == 0; }

int zx_dir_open(ZxDirIter *it, const char *dir)
{
  const char *d = (dir && *dir) ? dir : ".";
  DIR *dp = opendir(d);
  if (!dp) return 0;
  it->h = dp;
  return 1;
}

int zx_dir_next(ZxDirIter *it)
{
  DIR *dp = (DIR *)it->h;
  struct dirent *de;
  for (;;) {
    de = readdir(dp);
    if (!de) return 0;
    if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
    zx_strcpy(it->name, sizeof(it->name), de->d_name);
    it->size = 0;
    it->attrib = 0;
    it->mtime = 0;
    return 1;
  }
}

int zx_stat(const char *path, U64 *size, U32 *attrib, U64 *mtime, Bool *is_dir)
{
  struct stat st;
  if (stat(path, &st) != 0) return 0;
  if (size) *size = (U64)st.st_size;
  if (attrib) *attrib = S_ISDIR(st.st_mode) ? 0x10u : 0x20u;
  if (mtime) *mtime = FT_UNIX_DIFF + (U64)st.st_mtime * 10000000ULL;
  if (is_dir) *is_dir = S_ISDIR(st.st_mode) ? 1 : 0;
  return 1;
}

void zx_dir_close(ZxDirIter *it)
{
  if (it->h) closedir((DIR *)it->h);
  it->h = NULL;
}

int zx_mkdir(const char *path)
{
  if (mkdir(path, 0777) == 0) return 1;
  return errno == EEXIST;
}

int zx_set_mtime(const char *path, U64 ft)
{
  struct timeval tv[2];
  U64 secs = (ft - FT_UNIX_DIFF) / 10000000ULL;
  tv[0].tv_sec = (time_t)secs;
  tv[0].tv_usec = 0;
  tv[1] = tv[0];
  return utimes(path, tv) == 0;
}

int zx_set_attrib(const char *path, U32 attr) { (void)path; (void)attr; return 1; }

U64 zx_now_ft(void)
{
  struct timeval tv;
  gettimeofday(&tv, NULL);
  return FT_UNIX_DIFF + (U64)tv.tv_sec * 10000000ULL + (U64)tv.tv_usec * 10ULL;
}

static void parts_from_ft(U64 ft, struct tm *t)
{
  time_t secs = (time_t)((ft - FT_UNIX_DIFF) / 10000000ULL);
  struct tm *lt = localtime(&secs);
  if (lt) *t = *lt;
  else memset(t, 0, sizeof(*t));
}

void zx_ft_to_parts(U64 ft, U32 *y, U32 *mo, U32 *d, U32 *hh, U32 *mi, U32 *ss)
{
  struct tm t;
  parts_from_ft(ft, &t);
  *y = (U32)(t.tm_year + 1900);
  *mo = (U32)(t.tm_mon + 1);
  *d = (U32)t.tm_mday;
  *hh = (U32)t.tm_hour;
  *mi = (U32)t.tm_min;
  *ss = (U32)t.tm_sec;
}

/* host build stores names as UTF-8, which is what the tests compare against */
unsigned zx_ansi_to_utf16(const char *src, U8 *dst, unsigned cap)
{
  unsigned o = 0;
  const unsigned char *s = (const unsigned char *)src;
  while (*s) {
    U32 cp;
    unsigned extra, i;
    if (*s < 0x80) { cp = *s++; extra = 0; }
    else if ((*s & 0xE0) == 0xC0) { cp = (U32)(*s & 0x1F); extra = 1; s++; }
    else if ((*s & 0xF0) == 0xE0) { cp = (U32)(*s & 0x0F); extra = 2; s++; }
    else { cp = (U32)(*s & 0x07); extra = 3; s++; }
    for (i = 0; i < extra; i++) {
      if ((*s & 0xC0) != 0x80) { cp = '?'; break; }
      cp = (cp << 6) | (U32)(*s & 0x3F);
      s++;
    }
    if (cp >= 0x10000) {
      U32 v = cp - 0x10000;
      if (o + 4 > cap) break;
      dst[o++] = (U8)(0xD8 | (v >> 18));
      dst[o++] = (U8)((v >> 10) & 0xFF);
      dst[o++] = (U8)(0xDC | ((v >> 8) & 0x03));
      dst[o++] = (U8)(v & 0xFF);
    } else {
      if (o + 2 > cap) break;
      dst[o++] = (U8)cp;
      dst[o++] = (U8)(cp >> 8);
    }
  }
  if (o + 2 <= cap) { dst[o++] = 0; dst[o++] = 0; }
  return o;
}

unsigned zx_utf16_to_ansi(const U8 *src, unsigned srcBytes, char *dst, unsigned cap)
{
  unsigned i = 0, o = 0;
  while (i + 1 < srcBytes) {
    U32 c = (U32)src[i] | ((U32)src[i + 1] << 8);
    i += 2;
    if (c == 0) break;
    if (c >= 0xD800 && c < 0xDC00 && i + 1 < srcBytes) {
      U32 c2 = (U32)src[i] | ((U32)src[i + 1] << 8);
      if (c2 >= 0xDC00 && c2 < 0xE000) {
        c = 0x10000 + ((c - 0xD800) << 10) + (c2 - 0xDC00);
        i += 2;
      }
    }
    if (c < 0x80) {
      if (o + 1 >= cap) break;
      dst[o++] = (char)c;
    } else if (c < 0x800) {
      if (o + 2 >= cap) break;
      dst[o++] = (char)(0xC0 | (c >> 6));
      dst[o++] = (char)(0x80 | (c & 0x3F));
    } else if (c < 0x10000) {
      if (o + 3 >= cap) break;
      dst[o++] = (char)(0xE0 | (c >> 12));
      dst[o++] = (char)(0x80 | ((c >> 6) & 0x3F));
      dst[o++] = (char)(0x80 | (c & 0x3F));
    } else {
      if (o + 4 >= cap) break;
      dst[o++] = (char)(0xF0 | (c >> 18));
      dst[o++] = (char)(0x80 | ((c >> 12) & 0x3F));
      dst[o++] = (char)(0x80 | ((c >> 6) & 0x3F));
      dst[o++] = (char)(0x80 | (c & 0x3F));
    }
  }
  if (o < cap) dst[o++] = 0;
  return o;
}

/* only the host verification build uses a real main() */
int main(int argc, char **argv)
{
  return zx_main(argc, argv);
}

int zx_shell_reg(int unregister)
{
  (void)unregister;
  zx_outs("\nShell integration only applies to the Windows build.\n");
  return 2;
}
